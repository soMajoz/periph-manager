package com.periphmanager.android.state

import com.periphmanager.android.transport.Capabilities
import com.periphmanager.android.transport.BindCaptureEvent
import com.periphmanager.android.transport.ApexRuntimeEvent
import com.periphmanager.android.transport.ControllerEvent
import com.periphmanager.android.transport.ControllerContext
import com.periphmanager.android.transport.ControllerInputMode
import com.periphmanager.android.transport.EventSequenceTracker
import com.periphmanager.android.transport.HostEvent
import com.periphmanager.android.transport.GamepadCaptureEvent
import com.periphmanager.android.transport.GamepadMappingEvent
import com.periphmanager.android.transport.HostStatus
import com.periphmanager.android.transport.MetadataEvent
import com.periphmanager.android.transport.ParameterEvent
import com.periphmanager.android.transport.Pm1Client
import com.periphmanager.android.transport.ProfileFirmware
import com.periphmanager.android.transport.RawControllerEvent
import com.periphmanager.android.transport.RuntimeEvent
import com.periphmanager.android.transport.RuntimeState
import com.periphmanager.android.transport.SessionConsole
import com.periphmanager.android.transport.SessionConsoleKind
import com.periphmanager.android.transport.SequenceObservation
import java.io.Closeable
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.TimeUnit

data class DeviceSnapshot(
    val connected: Boolean = false,
    val synchronizing: Boolean = false,
    val transportLabel: String = "USB / CH343",
    val status: String = "Waiting for the controller",
    val runtime: RuntimeState? = null,
    val host: HostStatus? = null,
    val capabilities: Capabilities? = null,
    val params: Map<String, String> = emptyMap(),
    val firmware: ProfileFirmware? = null,
    val archive: ControllerArchive? = null,
    val methodPacks: Map<String, List<String>> = emptyMap(),
    val transfer: DeviceTransfer? = null,
    val activeContext: ControllerContext = ControllerContext.RUST,
    val inputMode: ControllerInputMode = ControllerInputMode.MOUSE,
    val apexRuntime: ApexRuntimeState? = null,
    val gamepadMapping: GamepadMappingSnapshot? = null,
    val gamepadMappingFresh: Boolean = false,
    val lastError: String? = null,
)

data class DeviceTransfer(
    val title: String,
    val completedBytes: Int,
    val totalBytes: Int,
    val unitLabel: String = "bytes",
) {
    val fraction: Float
        get() = if (totalBytes <= 0) 0f else
            (completedBytes.toFloat() / totalBytes.toFloat()).coerceIn(0f, 1f)
}

data class ApexRuntimeState(
    val phase: Int = 0,
    val jitterActive: Boolean = false,
    val armorArmed: Boolean = false,
    val leftButton: Boolean = false,
    val rightButton: Boolean = false,
    val shift: Boolean = false,
    val interact: Boolean = false,
    val jump: Boolean = false,
    val move: Boolean = false,
    val keysReleased: Boolean = true,
)

/**
 * Owns background I/O and publishes snapshots read from the ESP32.  Once a
 * controller accepts its opaque event-subscription opcode, this repository has no periodic T
 * refresh: runtime/host changes are applied only from ControllerEvent frames.
 */
class DeviceRepository(
    private val console: SessionConsole,
    private val onChanged: (DeviceSnapshot) -> Unit,
    private val calibrationStore: CalibrationStore? = null,
) : Closeable {
    private val worker: ScheduledExecutorService = Executors.newSingleThreadScheduledExecutor()
    private var client: Pm1Client? = null
    private var eventMode = false
    private var eventTracker = EventSequenceTracker()
    private var firmwareAttempted = false
    private var archiveAttempted = false
    private var snapshot = DeviceSnapshot()
    private var pendingProfileId: String? = null
    private var profileWriteScheduled = false
    private var nextCaptureToken = 1L
    private var pendingCaptureToken: Long? = null
    private var pendingCaptureCallback: ((Result<String>) -> Unit)? = null
    private var pendingGamepadCaptureToken: Long? = null
    private var pendingGamepadCaptureTarget: GamepadTargetId? = null
    private var pendingGamepadCaptureCallback: ((Result<GamepadCaptureEvent>) -> Unit)? = null
    private var pendingGamepadMutationRevision: Long? = null
    private var pendingGamepadMutationCallback: ((Result<Long>) -> Unit)? = null
    private val gamepadMappingModel = GamepadMappingModel()
    private val contextSelection = ConfirmedSelection<ControllerContext>()
    private val inputSelection = ConfirmedSelection<ControllerInputMode>()

    fun attach(newClient: Pm1Client) {
        worker.execute {
            client?.close()
            client = newClient
            newClient.setConsole(console)
            eventMode = false
            eventTracker = EventSequenceTracker()
            firmwareAttempted = false
            archiveAttempted = false
            pendingProfileId = null
            profileWriteScheduled = false
            contextSelection.reset()
            inputSelection.reset()
            completePendingBindingCapture(Result.failure(IllegalStateException("Controller session replaced")))
            completePendingGamepadCapture(Result.failure(IllegalStateException("Controller session replaced")))
            completePendingGamepadMutation(Result.failure(IllegalStateException("Controller session replaced")))
            gamepadMappingModel.replaceSession()
            publish(DeviceSnapshot(
                connected = true,
                synchronizing = true,
                transportLabel = newClient.transportLabel,
                status = "Reading state from ESP32...",
                transfer = DeviceTransfer("Connecting controller session", 0, 1, "steps"),
            ))
            console.push(SessionConsoleKind.INFO, "attached ${newClient.transportLabel}")
            eventMode = runCatching {
                newClient.startEventSession(
                    listener = { event -> worker.execute { applyControllerEvent(event) } },
                    onTransportError = { error -> worker.execute { handleTransportError(error) } },
                )
            }.onFailure { error ->
                console.push(SessionConsoleKind.WARN, error.message ?: "event mode unavailable")
            }.getOrDefault(false)
            // L/H/Q/F are loaded once at attach. Runtime is read explicitly
            // even in event mode so a newly attached transport starts from a
            // complete controller-owned snapshot before mutations are allowed.
            refreshInternal(includeRuntime = true)
        }
    }

    fun detach(message: String) {
        worker.execute {
            client?.close()
            client = null
            eventMode = false
            pendingProfileId = null
            profileWriteScheduled = false
            contextSelection.reset()
            inputSelection.reset()
            completePendingBindingCapture(Result.failure(IllegalStateException(message)))
            completePendingGamepadCapture(Result.failure(IllegalStateException(message)))
            completePendingGamepadMutation(Result.failure(IllegalStateException(message)))
            gamepadMappingModel.replaceSession()
            publish(DeviceSnapshot(status = message))
            console.push(SessionConsoleKind.WARN, message)
        }
    }

    /** Manual recovery only; normal live state arrives via PM1 events. */
    fun refresh() = worker.execute {
        if (eventMode) runCatching {
            client?.resubscribeEvents()?.let { eventTracker.seed(it.first, it.second) }
        }
        refreshInternal(includeRuntime = !eventMode)
    }

    fun toggleMacro() = enqueueWrite {
        val current = snapshot.params["macro_enabled"]?.let { it == "1" }
            ?: snapshot.runtime?.macroEnabled
            ?: false
        writeParameter("macro_enabled", if (current) "0" else "1")
    }

    fun selectContext(context: ControllerContext) {
        val next = contextSelection.request(context) ?: return
        worker.execute { sendContextSelection(next) }
    }

    fun selectInputMode(mode: ControllerInputMode) {
        val next = inputSelection.request(mode) ?: return
        worker.execute { sendInputSelection(next) }
    }

    fun setParameter(key: String, value: String) = enqueueWrite {
        if (key.startsWith("w_") && key.endsWith("_bind")) {
            val normalized = ControllerProfileEditor.normalizeBind(value)
            ControllerProfileEditor.bindingConflict(snapshot.params, key, normalized)?.let { conflict ->
                console.push(SessionConsoleKind.WARN, conflict)
                publish(snapshot.copy(status = "Activation binding is already in use", lastError = conflict))
                return@enqueueWrite
            }
            writeParameter(key, normalized)
            return@enqueueWrite
        }
        writeParameter(key, value)
    }

    fun beginBindCapture(onResult: (Result<String>) -> Unit) = worker.execute {
        mutationBlockReason()?.let { reason ->
            publish(snapshot.copy(status = reason))
            onResult(Result.failure(IllegalStateException(reason)))
            return@execute
        }
        completePendingBindingCapture(Result.failure(IllegalStateException("Binding capture replaced")))
        completePendingGamepadCapture(Result.failure(IllegalStateException("Gamepad capture replaced")))
        val active = client
        if (active == null) {
            onResult(Result.failure(IllegalStateException("Controller is not connected")))
            return@execute
        }
        val token = allocateCaptureToken()
        pendingCaptureToken = token
        pendingCaptureCallback = onResult
        try {
            active.beginBindCapture(token)
        } catch (error: Exception) {
            completePendingBindingCapture(Result.failure(error))
        }
    }

    fun cancelBindCapture() = worker.execute {
        pendingCaptureToken = null
        pendingCaptureCallback = null
        runCatching { client?.cancelBindCapture() }
            .onFailure { console.push(SessionConsoleKind.WARN, "unable to cancel binding capture") }
    }

    fun refreshGamepadMapping() = worker.execute {
        val active = client ?: return@execute
        recoverGamepadMapping(active)
    }

    fun mutateGamepadMapping(
        mutation: GamepadMutation,
        onResult: (Result<Long>) -> Unit = {},
    ) = worker.execute {
        mutationBlockReason()?.let { reason ->
            onResult(Result.failure(IllegalStateException(reason)))
            return@execute
        }
        if (pendingGamepadMutationRevision != null) {
            onResult(Result.failure(IllegalStateException("A gamepad mapping mutation is already pending")))
            return@execute
        }
        val active = client
        if (active == null) {
            onResult(Result.failure(IllegalStateException("Controller is not connected")))
            return@execute
        }
        pendingGamepadMutationCallback = onResult
        try {
            val expected = gamepadMappingModel.beginMutation(mutation.expectedRevision)
            pendingGamepadMutationRevision = expected
            val acknowledged = active.mutateGamepadMapping(mutation)
            check(acknowledged == expected) {
                "Controller acknowledged gamepad mapping revision $acknowledged, expected $expected"
            }
            publish(snapshot.copy(
                status = "Waiting for controller mapping confirmation",
                gamepadMapping = gamepadMappingModel.confirmed,
                gamepadMappingFresh = !gamepadMappingModel.needsRefresh,
                lastError = null,
            ))
            scheduleGamepadMappingRecovery(active, expected)
        } catch (error: Exception) {
            if (error.message.orEmpty().contains("time", ignoreCase = true)) {
                gamepadMappingModel.transientTimeout()
                publish(snapshot.copy(
                    status = "Controller mapping confirmation is delayed",
                    gamepadMapping = gamepadMappingModel.confirmed,
                    gamepadMappingFresh = !gamepadMappingModel.needsRefresh,
                    lastError = error.message,
                ))
                pendingGamepadMutationRevision?.let { scheduleGamepadMappingRecovery(active, it) }
            } else {
                gamepadMappingModel.rejectPending(error.message ?: "Controller rejected gamepad mapping")
                completePendingGamepadMutation(Result.failure(error))
                publish(snapshot.copy(
                    status = "Controller mapping change rejected",
                    gamepadMapping = gamepadMappingModel.confirmed,
                    gamepadMappingFresh = !gamepadMappingModel.needsRefresh,
                    lastError = error.message,
                ))
            }
        }
    }

    fun beginGamepadCapture(
        target: GamepadTargetId,
        onResult: (Result<GamepadCaptureEvent>) -> Unit,
    ) = worker.execute {
        mutationBlockReason()?.let { reason ->
            onResult(Result.failure(IllegalStateException(reason)))
            return@execute
        }
        if (pendingGamepadCaptureToken != null || pendingCaptureToken != null) {
            onResult(Result.failure(IllegalStateException("A physical input capture is already active")))
            return@execute
        }
        val active = client
        if (active == null) {
            onResult(Result.failure(IllegalStateException("Controller is not connected")))
            return@execute
        }
        val token = allocateCaptureToken()
        pendingGamepadCaptureToken = token
        pendingGamepadCaptureTarget = target
        pendingGamepadCaptureCallback = onResult
        try {
            active.beginGamepadCapture(token, target)
        } catch (error: Exception) {
            completePendingGamepadCapture(Result.failure(error))
        }
    }

    fun cancelGamepadCapture() = worker.execute {
        completePendingGamepadCapture(Result.failure(IllegalStateException("Gamepad capture cancelled")))
        runCatching { client?.cancelBindCapture() }
            .onFailure { console.push(SessionConsoleKind.WARN, "unable to cancel gamepad capture") }
    }

    fun toggleParameter(key: String) = enqueueWrite {
        val current = snapshot.params[key]?.let { it == "1" || it.equals("true", true) }
            ?: when (key) {
                "macro_enabled" -> snapshot.runtime?.macroEnabled == true
                else -> false
            }
        writeParameter(key, if (current) "0" else "1")
    }

    /** Coalesce rapid profile taps to the final choice while one serial write is in flight. */
    fun selectProfile(profileId: String) {
        synchronized(this) {
            pendingProfileId = profileId
            if (profileWriteScheduled) return
            profileWriteScheduled = true
        }
        worker.execute { drainProfileSelection() }
    }

    fun renameProfile(profileId: String, name: String) = enqueueWrite {
        try {
            val encoded = ControllerProfileEditor.rename(snapshot.params["profile_names"], profileId, name)
            writeParameter("profile_names", encoded)
        } catch (error: Exception) {
            publish(snapshot.copy(status = "Profile rename failed", lastError = error.message))
        }
    }

    fun moveProfile(profileId: String, delta: Int) = enqueueWrite {
        try {
            val encoded = ControllerProfileEditor.move(
                snapshot.params["profile_order"],
                availableProfileIds(),
                profileId,
                delta,
            )
            writeParameter("profile_order", encoded)
        } catch (error: Exception) {
            publish(snapshot.copy(status = "Profile reorder failed", lastError = error.message))
        }
    }

    fun setProfileParameter(profileId: String, field: String, value: String) = enqueueWrite {
        // The ESP32 runtime stores the mutually-exclusive attachment choice
        // in the legacy `muzzle` field. Keep Android and desktop in sync.
        if (field == "silencer") {
            writeParameter(profileKey(profileId, "muzzle"), if (value == "1") "Silencer" else "None")
        } else if (field == "muzzle_boost") {
            writeParameter(profileKey(profileId, "muzzle"), if (value == "1") "Muzzle Boost" else "None")
        } else if (field == "burst") {
            writeParameter(profileKey(profileId, "burst"), value)
            if (value == "1") writeParameter(profileKey(profileId, "gas"), "0")
        } else if (field == "gas") {
            writeParameter(profileKey(profileId, "gas"), value)
            if (value == "1") writeParameter(profileKey(profileId, "burst"), "0")
        } else if (field == "firemode") {
            val burst = !value.equals("Semi-auto", true) && !value.equals("single", true)
            writeParameter(profileKey(profileId, "firemode"), if (burst) "Burst (3)" else "Semi-auto")
            writeParameter(profileKey(profileId, "burst"), if (burst) "1" else "0")
        } else {
            writeParameter(profileKey(profileId, field), value)
        }
        if (field == "sight" || field == "muzzle") {
            val sight = if (field == "sight") value else snapshot.params[profileKey(profileId, "sight")] ?: "None"
            val muzzle = if (field == "muzzle") value else snapshot.params[profileKey(profileId, "muzzle")] ?: "None"
            applyStoredCalibration(profileId, sight, muzzle)
        }
    }

    /** Apply the Android calibration for the active sight/muzzle combination. */
    fun setRecoilCalibration(profileId: String, sight: String, muzzle: String, value: Float) = enqueueWrite {
        val normalized = calibrationStore?.set(profileId, sight, muzzle, value) ?: value.coerceIn(0.25f, 2.5f)
        writeParameter(profileKey(profileId, "calib"), formatCalibration(normalized))
    }

    fun toggleProfileParameter(profileId: String, field: String) = enqueueWrite {
        if (field == "silencer" || field == "muzzle_boost") {
            val key = profileKey(profileId, "muzzle")
            val current = snapshot.params[key].orEmpty()
            val target = if (field == "silencer") "Silencer" else "Muzzle Boost"
            writeParameter(key, if (current.equals(target, true)) "None" else target)
        } else if (field == "burst" || field == "gas") {
            val key = profileKey(profileId, field)
            val current = snapshot.params[key]?.let { it == "1" || it.equals("true", true) } == true
            writeParameter(key, if (current) "0" else "1")
            if (!current) writeParameter(profileKey(profileId, if (field == "burst") "gas" else "burst"), "0")
        } else {
            val key = profileKey(profileId, field)
            val current = snapshot.params[key]?.let { it == "1" || it.equals("true", true) } == true
            writeParameter(key, if (current) "0" else "1")
        }
    }

    fun uploadFirmware(bytes: ByteArray, onDone: (String) -> Unit = {}) = worker.execute {
        mutationBlockReason()?.let { reason ->
            publish(snapshot.copy(status = reason))
            onDone(reason)
            return@execute
        }
        try {
            val active = client ?: throw IllegalStateException("Controller is not connected")
            publish(snapshot.copy(
                transfer = DeviceTransfer("Uploading profile firmware", 0, bytes.size),
                status = "Uploading profile firmware",
                lastError = null,
            ))
            active.saveProfileFirmware(bytes) { completed, total ->
                publish(snapshot.copy(
                    transfer = DeviceTransfer("Uploading profile firmware", completed, total),
                    status = "Uploading profile firmware",
                ))
            }
            firmwareAttempted = false
            snapshot = snapshot.copy(firmware = null, transfer = null)
            refreshInternal(includeRuntime = !eventMode)
            onDone("Profile firmware uploaded")
        } catch (error: Exception) {
            publish(snapshot.copy(transfer = null, status = "Profile firmware upload failed", lastError = error.message))
            onDone(error.message ?: "Profile firmware upload failed")
        }
    }

    fun downloadFirmware(onData: (ByteArray?) -> Unit) = worker.execute {
        try {
            val active = client ?: throw IllegalStateException("Controller is not connected")
            publish(snapshot.copy(
                transfer = DeviceTransfer("Downloading profile firmware", 0, 0),
                status = "Downloading profile firmware",
                lastError = null,
            ))
            val firmware = active.loadProfileFirmware { completed, total ->
                publish(snapshot.copy(
                    transfer = DeviceTransfer("Downloading profile firmware", completed, total),
                    status = "Downloading profile firmware",
                ))
            }
            publish(snapshot.copy(transfer = null, status = "Profile firmware downloaded", lastError = null))
            onData(firmware?.raw)
        } catch (error: Exception) {
            publish(snapshot.copy(transfer = null, status = "Profile firmware download failed", lastError = error.message))
            onData(null)
        }
    }

    fun uploadArchive(bytes: ByteArray, onDone: (String) -> Unit = {}) = worker.execute {
        mutationBlockReason()?.let { reason ->
            publish(snapshot.copy(status = reason))
            onDone(reason)
            return@execute
        }
        try {
            val active = client ?: throw IllegalStateException("Controller is not connected")
            publish(snapshot.copy(
                transfer = DeviceTransfer("Preparing controller archive", 0, 1, "steps"),
                status = "Preparing controller archive",
                lastError = null,
            ))
            val decoded = ControllerArchiveCodec.decode(bytes)
            require(decoded.context == snapshot.activeContext) {
                "Archive context does not match the active controller context"
            }
            val encoded = ControllerArchiveCodec.encode(decoded)
            active.saveDeviceArchive(encoded) { completed, total ->
                publish(snapshot.copy(
                    transfer = DeviceTransfer("Uploading controller archive", completed, total),
                    status = "Uploading controller archive",
                ))
            }
            archiveAttempted = true
            publish(snapshot.copy(
                archive = decoded,
                methodPacks = methodPackSummary(decoded),
                transfer = null,
                status = "Controller archive uploaded",
            ))
            refreshInternal(includeRuntime = !eventMode)
            onDone("Device archive uploaded")
        } catch (error: Exception) {
            publish(snapshot.copy(transfer = null, status = "Device archive upload failed", lastError = error.message))
            onDone(error.message ?: "Device archive upload failed")
        }
    }

    fun downloadArchive(onData: (ByteArray?) -> Unit) = worker.execute {
        try {
            val active = client ?: throw IllegalStateException("Controller is not connected")
            publish(snapshot.copy(
                transfer = DeviceTransfer("Downloading controller archive", 0, 0),
                status = "Downloading controller archive",
                lastError = null,
            ))
            val bytes = active.loadDeviceArchive { completed, total ->
                publish(snapshot.copy(
                    transfer = DeviceTransfer("Downloading controller archive", completed, total),
                    status = "Downloading controller archive",
                ))
            }
            publish(snapshot.copy(transfer = null, status = "Controller archive downloaded", lastError = null))
            onData(bytes)
        } catch (error: Exception) {
            publish(snapshot.copy(transfer = null, status = "Device archive download failed", lastError = error.message))
            onData(null)
        }
    }

    fun saveCurrentPreset(name: String, onDone: (String) -> Unit = {}) = worker.execute {
        mutationBlockReason()?.let { reason ->
            publish(snapshot.copy(status = reason))
            onDone(reason)
            return@execute
        }
        try {
            val active = client ?: throw IllegalStateException("Controller is not connected")
            val archive = snapshot.archive
                ?: throw IllegalStateException("No controller archive is available for this context")
            val updated = ControllerArchiveEditor.savePreset(archive, currentPreset(name))
            persistControllerArchive(active, updated, "Preset saved on ESP32")
            onDone("Preset saved on ESP32")
        } catch (error: Exception) {
            val message = error.message ?: "Preset save failed"
            publish(snapshot.copy(status = "Preset save failed", lastError = message))
            onDone(message)
        }
    }

    fun deletePreset(name: String, onDone: (String) -> Unit = {}) = worker.execute {
        mutationBlockReason()?.let { reason ->
            publish(snapshot.copy(status = reason))
            onDone(reason)
            return@execute
        }
        try {
            val active = client ?: throw IllegalStateException("Controller is not connected")
            val archive = snapshot.archive
                ?: throw IllegalStateException("No controller archive is available for this context")
            val updated = ControllerArchiveEditor.deletePreset(archive, name)
            persistControllerArchive(active, updated, "Preset deleted from ESP32")
            onDone("Preset deleted from ESP32")
        } catch (error: Exception) {
            val message = error.message ?: "Preset delete failed"
            publish(snapshot.copy(status = "Preset delete failed", lastError = message))
            onDone(message)
        }
    }

    fun renamePreset(currentName: String, newName: String, onDone: (String) -> Unit = {}) = worker.execute {
        mutationBlockReason()?.let { reason ->
            publish(snapshot.copy(status = reason))
            onDone(reason)
            return@execute
        }
        try {
            val active = client ?: throw IllegalStateException("Controller is not connected")
            val archive = snapshot.archive
                ?: throw IllegalStateException("No controller archive is available for this context")
            val updated = ControllerArchiveEditor.renamePreset(archive, currentName, newName)
            persistControllerArchive(active, updated, "Preset renamed on ESP32")
            onDone("Preset renamed on ESP32")
        } catch (error: Exception) {
            val message = error.message ?: "Preset rename failed"
            publish(snapshot.copy(status = "Preset rename failed", lastError = message))
            onDone(message)
        }
    }

    fun applyPreset(name: String) = enqueueWrite {
        val preset = snapshot.archive?.presets?.get(name)
            ?: return@enqueueWrite publish(snapshot.copy(status = "Preset was not found on ESP32"))
        writeParameter("sensitivity", preset.sensitivity.toString())
        writeParameter("ads_sensitivity", preset.adsSensitivity.toString())
        writeParameter("fov", preset.fov.toString())
        writeParameter("humanizer_enabled", if (preset.humanize) "1" else "0")
        if ("pull_strength" in snapshot.params) {
            writeParameter("pull_strength", preset.pullStrength.toString())
        }
        if ("delay_ms" in snapshot.params) {
            writeParameter("delay_ms", preset.delayMs.toString())
        }
        val activeProfile = snapshot.runtime?.activeProfile
            ?: snapshot.params["active_weapon"]
        if (!activeProfile.isNullOrBlank()) {
            writeParameter(profileKey(activeProfile, "sight"), preset.sight)
            writeParameter(profileKey(activeProfile, "muzzle"), preset.muzzle)
        }
        publish(snapshot.copy(status = "Preset applied by ESP32", lastError = null))
    }

    fun importMethodPacks(
        files: List<Pair<String, ByteArray>>,
        onDone: (String) -> Unit = {},
    ) = worker.execute {
        mutationBlockReason()?.let { reason ->
            publish(snapshot.copy(status = reason))
            onDone(reason)
            return@execute
        }
        try {
            require(files.isNotEmpty()) { "No method-pack files were selected" }
            val active = client ?: throw IllegalStateException("Controller is not connected")
            var updated = snapshot.archive
                ?: throw IllegalStateException("No controller archive is available for this context")
            var methodCount = 0
            val packNames = linkedSetOf<String>()
            files.forEachIndexed { index, (fileName, bytes) ->
                publish(snapshot.copy(
                    transfer = DeviceTransfer("Preparing method packs", index, files.size, "files"),
                    status = "Preparing method packs",
                    lastError = null,
                ))
                val imported = ControllerMethodVault.importPack(updated, fileName, bytes)
                updated = imported.archive
                methodCount += imported.methodNames.size
                packNames += imported.packName
                publish(snapshot.copy(
                    transfer = DeviceTransfer("Preparing method packs", index + 1, files.size, "files"),
                    status = "Preparing method packs",
                ))
            }
            val destination = if (packNames.size == 1) packNames.single() else "${packNames.size} packs"
            val noun = if (methodCount == 1) "method" else "methods"
            val message = "Imported $methodCount $noun into $destination on ESP32"
            persistControllerArchive(active, updated, message)
            onDone(message)
        } catch (error: Exception) {
            val message = error.message ?: "Method-pack import failed"
            publish(snapshot.copy(transfer = null, status = "Method-pack import failed", lastError = message))
            onDone(message)
        }
    }

    fun exportMethodPack(packName: String, onData: (ByteArray?) -> Unit) = worker.execute {
        try {
            val archive = snapshot.archive
                ?: throw IllegalStateException("No controller archive is available for this context")
            onData(ControllerMethodVault.exportPack(archive.macroVault, packName))
        } catch (error: Exception) {
            publish(snapshot.copy(status = "Method-pack export failed", lastError = error.message))
            onData(null)
        }
    }

    fun deleteMethodPack(packName: String, onDone: (String) -> Unit = {}) = worker.execute {
        mutationBlockReason()?.let { reason ->
            publish(snapshot.copy(status = reason))
            onDone(reason)
            return@execute
        }
        try {
            val active = client ?: throw IllegalStateException("Controller is not connected")
            val archive = snapshot.archive
                ?: throw IllegalStateException("No controller archive is available for this context")
            val updated = ControllerMethodVault.deletePack(archive, packName)
            val message = "Deleted $packName from ESP32"
            persistControllerArchive(active, updated, message)
            onDone(message)
        } catch (error: Exception) {
            val message = error.message ?: "Method-pack delete failed"
            publish(snapshot.copy(status = "Method-pack delete failed", lastError = message))
            onDone(message)
        }
    }

    private fun writeParameter(key: String, value: String) {
        mutationBlockReason()?.let { reason ->
            publish(snapshot.copy(status = reason))
            return
        }
        val active = client ?: return publish(snapshot.copy(status = "Controller is not connected"))
        try {
            active.setHotParam(key, value)
            // A selector change is acknowledged synchronously by PARAM_OK.
            // Some BLE firmware builds do not mirror that write back through
            // the event stream, so keep the attachment selector in the UI in
            // sync immediately. The next controller event/snapshot remains
            // authoritative and will reconcile this value if necessary.
            val nextParams = if (isProfileModuleParameter(key)) {
                optimisticProfileModuleParams(key, value)
            } else {
                snapshot.params
            }
            publish(snapshot.copy(
                connected = true,
                status = "Waiting for ESP32 event",
                params = nextParams,
                lastError = null,
            ))
            if (!eventMode && client === active) refreshInternal(includeRuntime = true, readDeviceDetails = false)
        } catch (error: Exception) {
            console.push(SessionConsoleKind.ERROR, error.message ?: "controller rejected update")
            publish(snapshot.copy(status = "ESP32 rejected the update", lastError = error.message))
        }
    }

    private fun isProfileModuleParameter(key: String): Boolean =
        key.startsWith("w_") && listOf(
            "_sight", "_muzzle", "_burst", "_gas", "_burst_delay",
            "_extmag", "_clicker", "_hipfire", "_firemode",
        ).any(key::endsWith)

    private fun optimisticProfileModuleParams(key: String, value: String): Map<String, String> {
        val next = snapshot.params.toMutableMap()
        next[key] = value
        if (key.endsWith("_burst") && value == "1") {
            next[key.removeSuffix("_burst") + "_gas"] = "0"
        } else if (key.endsWith("_gas") && value == "1") {
            next[key.removeSuffix("_gas") + "_burst"] = "0"
        }
        return next
    }

    private fun currentPreset(name: String): ControllerPreset {
        val activeProfile = snapshot.runtime?.activeProfile
            ?: snapshot.params["active_weapon"]
        fun profileValue(field: String): String = activeProfile
            ?.let { snapshot.params[profileKey(it, field)] }
            ?: "None"
        return ControllerPreset(
            name = name,
            packName = snapshot.params["pack_name"],
            macroName = snapshot.params["macro_name"] ?: "None",
            sight = profileValue("sight"),
            muzzle = profileValue("muzzle"),
            sensitivity = snapshot.params["sensitivity"]?.toDoubleOrNull() ?: 0.4,
            adsSensitivity = snapshot.params["ads_sensitivity"]?.toDoubleOrNull() ?: 0.833,
            fov = snapshot.params["fov"]?.toIntOrNull()?.coerceIn(0, 65_535) ?: 78,
            pullStrength = snapshot.params["pull_strength"]?.toIntOrNull()?.coerceIn(0, 65_535) ?: 100,
            humanize = snapshot.params["humanizer_enabled"] == "1",
            delayMs = snapshot.params["delay_ms"]?.toLongOrNull()?.coerceAtLeast(0L) ?: 15L,
            triggerButton = snapshot.params["trigger_bind"],
            toggleButton = snapshot.params["toggle_bind"],
        )
    }

    private fun persistControllerArchive(
        active: Pm1Client,
        updated: ControllerArchive,
        status: String,
    ) {
        publish(snapshot.copy(
            transfer = DeviceTransfer("Preparing controller archive", 0, 1, "steps"),
            status = "Preparing controller archive",
            lastError = null,
        ))
        val encoded = ControllerArchiveCodec.encode(updated)
        try {
            active.saveDeviceArchive(encoded) { completed, total ->
                publish(snapshot.copy(
                    transfer = DeviceTransfer("Saving controller archive", completed, total),
                    status = "Saving controller archive",
                ))
            }
        } catch (error: Exception) {
            publish(snapshot.copy(transfer = null))
            throw error
        }
        archiveAttempted = true
        publish(snapshot.copy(
            archive = updated,
            methodPacks = methodPackSummary(updated),
            transfer = null,
            status = status,
            lastError = null,
        ))
    }

    private fun methodPackSummary(archive: ControllerArchive?): Map<String, List<String>> {
        if (archive == null) return emptyMap()
        return runCatching { ControllerMethodVault.listPacks(archive.macroVault) }
            .onFailure { error ->
                console.push(SessionConsoleKind.WARN, error.message ?: "controller method-pack index read failed")
            }
            .getOrDefault(emptyMap())
    }

    private fun enqueueWrite(action: () -> Unit) {
        worker.execute {
            mutationBlockReason()?.let { reason ->
                publish(snapshot.copy(status = reason))
                return@execute
            }
            action()
        }
    }

    private fun sendContextSelection(target: ControllerContext) {
        mutationBlockReason()?.let { reason ->
            val next = contextSelection.failed(target)
            publish(snapshot.copy(status = reason))
            if (next != null) sendContextSelection(next)
            return
        }
        val active = client
        if (active == null) {
            val next = contextSelection.failed(target)
            publish(snapshot.copy(status = "Controller is not connected"))
            if (next != null) sendContextSelection(next)
            return
        }
        try {
            active.selectContext(target)
            publish(snapshot.copy(status = "Waiting for controller context", lastError = null))
            if (eventMode) scheduleSelectionRecovery(active, target, null)
            else recoverAuthoritativeSelection(active)
        } catch (error: Exception) {
            val next = contextSelection.failed(target)
            publish(snapshot.copy(status = "Context switch failed", lastError = error.message))
            if (next != null) sendContextSelection(next)
        }
    }

    private fun sendInputSelection(target: ControllerInputMode) {
        mutationBlockReason()?.let { reason ->
            val next = inputSelection.failed(target)
            publish(snapshot.copy(status = reason))
            if (next != null) sendInputSelection(next)
            return
        }
        val active = client
        if (active == null) {
            val next = inputSelection.failed(target)
            publish(snapshot.copy(status = "Controller is not connected"))
            if (next != null) sendInputSelection(next)
            return
        }
        try {
            active.selectInputMode(target)
            publish(snapshot.copy(status = "Waiting for controller input mode", lastError = null))
            if (eventMode) scheduleSelectionRecovery(active, null, target)
            else recoverAuthoritativeSelection(active)
        } catch (error: Exception) {
            val next = inputSelection.failed(target)
            publish(snapshot.copy(status = "Input mode switch failed", lastError = error.message))
            if (next != null) sendInputSelection(next)
        }
    }

    private fun scheduleSelectionRecovery(
        active: Pm1Client,
        context: ControllerContext?,
        input: ControllerInputMode?,
    ) {
        worker.schedule({
            if (client !== active || !eventMode) return@schedule
            val stillWaiting = context?.let(contextSelection::awaiting) == true ||
                input?.let(inputSelection::awaiting) == true
            if (stillWaiting) recoverAuthoritativeSelection(active)
        }, SELECTION_CONFIRMATION_TIMEOUT_MS, TimeUnit.MILLISECONDS)
    }

    private fun recoverAuthoritativeSelection(active: Pm1Client) {
        runCatching { active.runtime() }
            .onSuccess { runtime ->
                if (acceptSelection(runtime.context, runtime.inputMode)) {
                    refreshInternal(includeRuntime = true, readDeviceDetails = false)
                }
            }
            .onFailure { error ->
                console.push(SessionConsoleKind.WARN, error.message ?: "selection confirmation timed out")
            }
    }

    private fun acceptSelection(
        context: ControllerContext,
        input: ControllerInputMode,
    ): Boolean {
        val contextObservation = contextSelection.observe(context)
        val inputObservation = inputSelection.observe(input)
        contextObservation.next?.let(::sendContextSelection)
        inputObservation.next?.let(::sendInputSelection)
        return contextObservation.publish && inputObservation.publish
    }

    private fun mutationBlockReason(): String? = DeviceMutationGate.blockReason(
        connected = snapshot.connected,
        synchronizing = snapshot.synchronizing,
    )

    private fun drainProfileSelection() {
        val profileId = synchronized(this) {
            val next = pendingProfileId
            pendingProfileId = null
            next
        }
        if (profileId != null) {
            val batch = ControllerProfileEditor.activationBatch(snapshot.params, profileId)
            batch.forEach { (key, value) -> writeParameter(key, value) }
            val values = batch.toMap()
            applyStoredCalibration(
                profileId,
                values[profileKey(profileId, "sight")] ?: "None",
                values[profileKey(profileId, "muzzle")] ?: "None",
            )
        }
        val continueDraining = synchronized(this) {
            if (pendingProfileId == null) {
                profileWriteScheduled = false
                false
            } else true
        }
        if (continueDraining) worker.execute { drainProfileSelection() }
    }

    private fun profileKey(profileId: String, field: String): String =
        "w_${profileId.replace(' ', '_')}_$field"

    private fun availableProfileIds(): List<String> {
        val firmwareIds = snapshot.firmware?.profiles.orEmpty().map { it.id }
        if (firmwareIds.isNotEmpty()) return firmwareIds
        val ids = linkedSetOf<String>()
        val encodedOrder = snapshot.params["profile_order"]
        if (!encodedOrder.isNullOrBlank()) runCatching {
            val array = org.json.JSONArray(encodedOrder)
            for (index in 0 until array.length()) array.optString(index).takeIf { it.isNotBlank() }?.let(ids::add)
        }
        snapshot.runtime?.activeProfile?.takeIf { it.isNotBlank() }?.let(ids::add)
        snapshot.params.keys.forEach { key ->
            if (key.startsWith("w_") && key.endsWith("_bind")) {
                ids += key.removePrefix("w_").removeSuffix("_bind")
            }
        }
        return ids.toList()
    }

    private fun refreshInternal(
        includeRuntime: Boolean = true,
        readDeviceDetails: Boolean = true,
    ) {
        val active = client ?: return
        val totalSteps = 1 +
            (if (includeRuntime) 1 else 0) +
            (if (readDeviceDetails) 2 else 0) +
            (if (!firmwareAttempted) 1 else 0) +
            (if (!archiveAttempted) 1 else 0) +
            (if (readDeviceDetails) 1 else 0)
        var completedSteps = 0
        fun stage(title: String) {
            publish(snapshot.copy(
                connected = true,
                synchronizing = true,
                transfer = DeviceTransfer(title, completedSteps, totalSteps, "steps"),
                status = title,
                lastError = null,
            ))
        }
        fun finishStep() { completedSteps += 1 }
        try {
            stage("Reading controller settings")
            val params = active.hotParams()
            finishStep()
            val runtime = if (includeRuntime) {
                stage("Reading runtime state")
                active.runtime().also { finishStep() }
            } else snapshot.runtime
            val host = if (readDeviceDetails) {
                stage("Reading USB host state")
                active.hostStatus().also { finishStep() }
            } else snapshot.host
            val capabilities = if (readDeviceDetails) {
                stage("Reading controller capacity")
                active.capabilities().also { finishStep() }
            } else snapshot.capabilities
            val firmware = if (firmwareAttempted) {
                snapshot.firmware
            } else {
                stage("Reading profile firmware")
                runCatching {
                    active.loadProfileFirmware { completed, total ->
                        publish(snapshot.copy(
                            transfer = DeviceTransfer("Reading profile firmware", completed, total),
                            status = "Reading profile firmware",
                        ))
                    }
                }
                    .onSuccess { firmwareAttempted = true }
                    .onFailure { error ->
                        // Keep the rest of the controller snapshot usable, but
                        // do not permanently hide modules after one interrupted
                        // PMFW transfer. A later refresh may retry it.
                        firmwareAttempted = false
                        console.push(SessionConsoleKind.WARN, error.message ?: "profile firmware read failed")
                    }
                    .getOrElse { snapshot.firmware }
                    .also { finishStep() }
            }
            val archive = if (archiveAttempted) {
                snapshot.archive
            } else {
                stage("Reading controller archive")
                runCatching {
                    active.loadDeviceArchive { completed, total ->
                        publish(snapshot.copy(
                            transfer = DeviceTransfer("Reading controller archive", completed, total),
                            status = "Reading controller archive",
                        ))
                    }?.let(ControllerArchiveCodec::decode)
                }
                    .onSuccess { archiveAttempted = true }
                    .onFailure { error ->
                        archiveAttempted = false
                        console.push(SessionConsoleKind.WARN, error.message ?: "controller archive read failed")
                    }
                    .getOrElse { snapshot.archive }
                    .also { finishStep() }
            }
            if (readDeviceDetails) {
                stage("Reading gamepad mapping")
                runCatching { active.gamepadMappingSnapshot() }
                    .onSuccess { mapping -> gamepadMappingModel.acceptSnapshot(mapping) }
                    .onFailure { error ->
                        console.push(
                            SessionConsoleKind.WARN,
                            error.message ?: "gamepad mapping read failed",
                        )
                    }
                finishStep()
            }
            publish(snapshot.copy(
                connected = true,
                synchronizing = false,
                status = "Synchronized with ESP32",
                runtime = runtime,
                host = host,
                capabilities = capabilities,
                params = params,
                firmware = firmware,
                archive = archive,
                methodPacks = methodPackSummary(archive),
                transfer = null,
                activeContext = runtime?.context ?: snapshot.activeContext,
                inputMode = runtime?.inputMode ?: snapshot.inputMode,
                gamepadMapping = gamepadMappingModel.confirmed,
                gamepadMappingFresh = !gamepadMappingModel.needsRefresh,
                lastError = null,
            ))
            runtime?.activeProfile?.takeIf { it.isNotBlank() }?.let { profileId ->
                applyStoredCalibration(
                    profileId,
                    params[profileKey(profileId, "sight")] ?: "None",
                    params[profileKey(profileId, "muzzle")] ?: "None",
                )
            }
        } catch (error: Exception) {
            console.push(SessionConsoleKind.ERROR, error.message ?: "controller read failed")
            publish(snapshot.copy(
                connected = false,
                synchronizing = false,
                transfer = null,
                status = "Controller read failed",
                lastError = error.message,
            ))
        }
    }

    private fun applyControllerEvent(event: ControllerEvent) {
        when (eventTracker.observe(event.bootId, event.sequence)) {
            SequenceObservation.GAP, SequenceObservation.BOOT_CHANGED -> {
                console.push(SessionConsoleKind.WARN, "event gap detected; requesting snapshot")
                gamepadMappingModel.markEventGap()
                publish(snapshot.copy(
                    gamepadMapping = gamepadMappingModel.confirmed,
                    gamepadMappingFresh = !gamepadMappingModel.needsRefresh,
                    status = "Controller event gap; refreshing mapping",
                ))
                // Capture results are tokenized and self-contained; losing one
                // here would force the user to arm the bind again even though
                // the physical key reached the controller correctly.
                if (event is BindCaptureEvent && pendingCaptureToken == event.token) {
                    completePendingBindingCapture(Result.success(event.label))
                }
                if (event is GamepadCaptureEvent &&
                    pendingGamepadCaptureToken == event.token &&
                    pendingGamepadCaptureTarget == event.target
                ) {
                    completePendingGamepadCapture(Result.success(event))
                }
                if (eventMode && client != null) {
                    runCatching {
                        client?.resubscribeEvents()?.let { eventTracker.seed(it.first, it.second) }
                            ?: error("Controller rejected event resubscription")
                        client?.let(::recoverGamepadMapping)
                    }.onFailure { handleTransportError(it) }
                }
                return
            }
            SequenceObservation.DUPLICATE, SequenceObservation.STALE -> return
            SequenceObservation.FIRST, SequenceObservation.CONTIGUOUS -> Unit
        }
        when (event) {
            is RuntimeEvent -> {
                if (!acceptSelection(event.context, event.inputMode)) return
                publish(snapshot.copy(
                    connected = true,
                    status = "Synchronized with ESP32",
                    runtime = RuntimeState(
                        macroEnabled = event.macroEnabled,
                        streaming = event.streaming,
                        activeProfile = event.activeProfile.ifEmpty { "—" },
                        crouching = event.crouching,
                        keyboardCrouch = event.keyboardCrouch,
                        keyboardAds = event.keyboardAds,
                        context = event.context,
                        inputMode = event.inputMode,
                    ),
                    activeContext = event.context,
                    inputMode = event.inputMode,
                    apexRuntime = null,
                    lastError = null,
                ))
            }
            is ApexRuntimeEvent -> {
                if (!acceptSelection(ControllerContext.APEX, event.inputMode)) return
                publish(snapshot.copy(
                    connected = true,
                    status = "Synchronized with ESP32",
                    activeContext = ControllerContext.APEX,
                    inputMode = event.inputMode,
                    apexRuntime = ApexRuntimeState(
                        phase = event.phase,
                        jitterActive = event.jitterActive,
                        armorArmed = event.armorArmed,
                        leftButton = event.leftButton,
                        rightButton = event.rightButton,
                        shift = event.shift,
                        interact = event.interact,
                        jump = event.jump,
                        move = event.move,
                        keysReleased = event.keysReleased,
                    ),
                    lastError = null,
                ))
            }
            is ParameterEvent -> {
                if (event.context != snapshot.activeContext) return
                val nextRuntime = when (event.key) {
                    "macro_enabled" -> snapshot.runtime?.copy(macroEnabled = event.value == "1")
                    "active_weapon" -> snapshot.runtime?.copy(activeProfile = event.value)
                    else -> snapshot.runtime
                }
                publish(snapshot.copy(
                    connected = true,
                    status = "Synchronized with ESP32",
                    params = snapshot.params + (event.key to event.value),
                    runtime = nextRuntime,
                    lastError = null,
                ))
            }
            is HostEvent -> publish(snapshot.copy(
                connected = true,
                host = HostStatus(
                    ready = event.ready,
                    mouseActive = event.mouseActive,
                    address = event.address,
                    interfaceNumber = event.interfaceNumber,
                    buttonCount = event.buttonCount,
                    eventCount = event.eventCount,
                ),
                status = "Synchronized with ESP32",
                lastError = null,
            ))
            is BindCaptureEvent -> {
                if (pendingCaptureToken == event.token) {
                    completePendingBindingCapture(Result.success(event.label))
                }
            }
            is GamepadCaptureEvent -> {
                if (pendingGamepadCaptureToken == event.token &&
                    pendingGamepadCaptureTarget == event.target
                ) {
                    completePendingGamepadCapture(Result.success(event))
                }
            }
            is GamepadMappingEvent -> acceptGamepadMapping(event.snapshot)
            is MetadataEvent -> {
                if (!acceptSelection(event.context, event.inputMode)) return
                val contextChanged = event.context != snapshot.activeContext
                publish(snapshot.copy(
                    connected = true,
                    activeContext = event.context,
                    inputMode = event.inputMode,
                    params = if (contextChanged) emptyMap() else snapshot.params,
                    firmware = if (contextChanged || event.changed.contains("profiles", true)) null else snapshot.firmware,
                    archive = if (contextChanged || event.changed.contains("archive", true)) null else snapshot.archive,
                    methodPacks = if (contextChanged || event.changed.contains("archive", true)) emptyMap() else snapshot.methodPacks,
                    apexRuntime = if (event.context == ControllerContext.APEX) snapshot.apexRuntime else null,
                    gamepadMapping = gamepadMappingModel.confirmed,
                    gamepadMappingFresh = !gamepadMappingModel.needsRefresh,
                    status = if (contextChanged) "Controller context changed" else "Controller metadata changed",
                ))
                if (contextChanged || event.changed.contains("context", true) ||
                    event.changed.contains("profiles", ignoreCase = true) ||
                    event.changed.contains("archive", ignoreCase = true)) {
                    firmwareAttempted = false
                    if (contextChanged || event.changed.contains("archive", true)) archiveAttempted = false
                    refreshInternal(includeRuntime = false, readDeviceDetails = false)
                }
            }
            is RawControllerEvent -> console.push(SessionConsoleKind.INFO, "event ${event.type} ignored")
        }
    }

    private fun handleTransportError(error: Throwable) {
        if (client != null) {
            contextSelection.reset()
            inputSelection.reset()
            completePendingBindingCapture(Result.failure(error))
            completePendingGamepadCapture(Result.failure(error))
            completePendingGamepadMutation(Result.failure(error))
            gamepadMappingModel.markEventGap()
            publish(snapshot.copy(
                connected = false,
                synchronizing = false,
                status = "Controller event channel failed",
                gamepadMapping = gamepadMappingModel.confirmed,
                gamepadMappingFresh = !gamepadMappingModel.needsRefresh,
                lastError = error.message,
            ))
        }
    }

    private fun allocateCaptureToken(): Long {
        val token = nextCaptureToken.coerceIn(1L, 0xffff_ffffL)
        nextCaptureToken = if (token == 0xffff_ffffL) 1L else token + 1L
        return token
    }

    private fun completePendingBindingCapture(result: Result<String>) {
        val callback = pendingCaptureCallback ?: return
        pendingCaptureToken = null
        pendingCaptureCallback = null
        callback(result)
    }

    private fun completePendingGamepadCapture(result: Result<GamepadCaptureEvent>) {
        val callback = pendingGamepadCaptureCallback ?: run {
            pendingGamepadCaptureToken = null
            pendingGamepadCaptureTarget = null
            return
        }
        pendingGamepadCaptureToken = null
        pendingGamepadCaptureTarget = null
        pendingGamepadCaptureCallback = null
        callback(result)
    }

    private fun completePendingGamepadMutation(result: Result<Long>) {
        val callback = pendingGamepadMutationCallback
        pendingGamepadMutationRevision = null
        pendingGamepadMutationCallback = null
        callback?.invoke(result)
    }

    private fun acceptGamepadMapping(mapping: GamepadMappingSnapshot) {
        val expected = pendingGamepadMutationRevision
        val accepted = gamepadMappingModel.acceptSnapshot(mapping)
        if (!accepted) return
        if (expected != null) {
            if (mapping.revision == expected) {
                completePendingGamepadMutation(Result.success(mapping.revision))
            } else {
                completePendingGamepadMutation(Result.failure(
                    IllegalStateException(
                        "Controller mapping revision ${mapping.revision} superseded $expected",
                    ),
                ))
            }
        }
        publish(snapshot.copy(
            connected = true,
            gamepadMapping = gamepadMappingModel.confirmed,
            gamepadMappingFresh = !gamepadMappingModel.needsRefresh,
            status = "Controller mapping confirmed",
            lastError = null,
        ))
    }

    private fun recoverGamepadMapping(active: Pm1Client) {
        runCatching { active.gamepadMappingSnapshot() }
            .onSuccess { mapping ->
                val expected = pendingGamepadMutationRevision
                acceptGamepadMapping(mapping)
                if (expected != null && pendingGamepadMutationRevision == expected &&
                    mapping.revision != expected
                ) {
                    val error = IllegalStateException(
                        "Controller mapping revision ${mapping.revision} did not confirm $expected",
                    )
                    gamepadMappingModel.rejectPending(error.message.orEmpty())
                    completePendingGamepadMutation(Result.failure(error))
                    publish(snapshot.copy(
                        gamepadMapping = gamepadMappingModel.confirmed,
                        gamepadMappingFresh = !gamepadMappingModel.needsRefresh,
                        status = "Controller mapping change rejected",
                        lastError = error.message,
                    ))
                }
            }
            .onFailure { error ->
                console.push(SessionConsoleKind.WARN, error.message ?: "gamepad mapping refresh failed")
                publish(snapshot.copy(
                    gamepadMapping = gamepadMappingModel.confirmed,
                    gamepadMappingFresh = !gamepadMappingModel.needsRefresh,
                    status = "Controller mapping refresh failed",
                    lastError = error.message,
                ))
                val expected = pendingGamepadMutationRevision
                if (expected != null) {
                    gamepadMappingModel.rejectPending(error.message ?: "Gamepad mapping refresh failed")
                    completePendingGamepadMutation(Result.failure(error))
                }
            }
    }

    private fun scheduleGamepadMappingRecovery(active: Pm1Client, revision: Long) {
        worker.schedule({
            if (client === active && pendingGamepadMutationRevision == revision) {
                recoverGamepadMapping(active)
            }
        }, GAMEPAD_MAPPING_CONFIRMATION_TIMEOUT_MS, TimeUnit.MILLISECONDS)
    }

    @Synchronized
    private fun publish(next: DeviceSnapshot) {
        snapshot = next
        onChanged(next)
    }

    private fun applyStoredCalibration(profileId: String, sight: String, muzzle: String) {
        val store = calibrationStore ?: return
        writeParameter(
            profileKey(profileId, "calib"),
            formatCalibration(store.multiplier(profileId, sight, muzzle)),
        )
    }

    private fun formatCalibration(value: Float): String = "%.4f".format(java.util.Locale.US, value)

    override fun close() {
        worker.execute { client?.close(); client = null }
        worker.shutdownNow()
    }

    private companion object {
        const val SELECTION_CONFIRMATION_TIMEOUT_MS = 1_500L
        const val GAMEPAD_MAPPING_CONFIRMATION_TIMEOUT_MS = 1_500L
    }

}
