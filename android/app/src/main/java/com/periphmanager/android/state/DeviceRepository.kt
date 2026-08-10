package com.periphmanager.android.state

import android.util.Log
import com.periphmanager.android.transport.Capabilities
import com.periphmanager.android.transport.BindCaptureEvent
import com.periphmanager.android.transport.ApexRuntimeEvent
import com.periphmanager.android.transport.ControllerEvent
import com.periphmanager.android.transport.ControllerContext
import com.periphmanager.android.transport.ControllerInputMode
import com.periphmanager.android.transport.EventSequenceTracker
import com.periphmanager.android.transport.HostEvent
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
    val activeContext: ControllerContext = ControllerContext.RUST,
    val inputMode: ControllerInputMode = ControllerInputMode.MOUSE,
    val apexRuntime: ApexRuntimeState? = null,
    val lastError: String? = null,
)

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
) : Closeable {
    private val worker: ScheduledExecutorService = Executors.newSingleThreadScheduledExecutor()
    private var client: Pm1Client? = null
    private var eventMode = false
    private var eventTracker = EventSequenceTracker()
    private var firmwareAttempted = false
    private var snapshot = DeviceSnapshot()
    private var pendingProfileId: String? = null
    private var profileWriteScheduled = false
    private var nextCaptureToken = 1L
    private var pendingCaptureToken: Long? = null
    private var pendingCaptureCallback: ((Result<String>) -> Unit)? = null

    fun attach(newClient: Pm1Client) {
        worker.execute {
            client?.close()
            client = newClient
            newClient.setConsole(console)
            eventMode = false
            eventTracker = EventSequenceTracker()
            firmwareAttempted = false
            pendingProfileId = null
            profileWriteScheduled = false
            completePendingBindingCapture(Result.failure(IllegalStateException("Controller session replaced")))
            publish(DeviceSnapshot(
                connected = true,
                synchronizing = true,
                transportLabel = newClient.transportLabel,
                status = "Reading state from ESP32...",
            ))
            console.push(SessionConsoleKind.INFO, "attached ${newClient.transportLabel}")
            eventMode = runCatching {
                newClient.startEventSession(
                    listener = { event -> worker.execute { applyControllerEvent(event) } },
                    onTransportError = { error -> worker.execute { handleTransportError(error) } },
                )
            }.onFailure { error ->
                Log.i(TAG, "Event mode unavailable; using legacy commands", error)
            }.getOrDefault(false)
            // L/H/Q/F are loaded once at attach. Runtime is supplied by the
            // initial event snapshot when event mode is available.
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
            completePendingBindingCapture(Result.failure(IllegalStateException(message)))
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

    fun selectContext(context: ControllerContext) = enqueueWrite {
        val active = client ?: return@enqueueWrite publish(snapshot.copy(status = "Controller is not connected"))
        try {
            active.selectContext(context)
            publish(snapshot.copy(status = "Waiting for controller context", lastError = null))
        } catch (error: Exception) {
            publish(snapshot.copy(status = "Context switch failed", lastError = error.message))
        }
    }

    fun selectInputMode(mode: ControllerInputMode) = enqueueWrite {
        val active = client ?: return@enqueueWrite publish(snapshot.copy(status = "Controller is not connected"))
        try {
            active.selectInputMode(mode)
            publish(snapshot.copy(status = "Waiting for controller input mode", lastError = null))
        } catch (error: Exception) {
            publish(snapshot.copy(status = "Input mode switch failed", lastError = error.message))
        }
    }

    fun setParameter(key: String, value: String) = enqueueWrite { writeParameter(key, value) }

    fun beginBindCapture(onResult: (Result<String>) -> Unit) = worker.execute {
        mutationBlockReason()?.let { reason ->
            publish(snapshot.copy(status = reason))
            onResult(Result.failure(IllegalStateException(reason)))
            return@execute
        }
        completePendingBindingCapture(Result.failure(IllegalStateException("Binding capture replaced")))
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
            .onFailure { Log.w(TAG, "Unable to cancel controller binding capture", it) }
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
        } else {
            writeParameter(profileKey(profileId, field), value)
        }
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
            active.saveProfileFirmware(bytes)
            firmwareAttempted = false
            snapshot = snapshot.copy(firmware = null)
            refreshInternal(includeRuntime = !eventMode)
            onDone("Profile firmware uploaded")
        } catch (error: Exception) {
            publish(snapshot.copy(status = "Profile firmware upload failed", lastError = error.message))
            onDone(error.message ?: "Profile firmware upload failed")
        }
    }

    fun downloadFirmware(onData: (ByteArray?) -> Unit) = worker.execute {
        try {
            onData(client?.loadProfileFirmware()?.raw)
        } catch (error: Exception) {
            publish(snapshot.copy(status = "Profile firmware download failed", lastError = error.message))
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
            active.saveDeviceArchive(bytes)
            refreshInternal(includeRuntime = !eventMode)
            onDone("Device archive uploaded")
        } catch (error: Exception) {
            publish(snapshot.copy(status = "Device archive upload failed", lastError = error.message))
            onDone(error.message ?: "Device archive upload failed")
        }
    }

    fun downloadArchive(onData: (ByteArray?) -> Unit) = worker.execute {
        try {
            onData(client?.loadDeviceArchive())
        } catch (error: Exception) {
            publish(snapshot.copy(status = "Device archive download failed", lastError = error.message))
            onData(null)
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
            // PARAM_OK acknowledges the write, but the ESP32 event is the
            // only authority allowed to change the live snapshot.
            publish(snapshot.copy(
                connected = true,
                status = "Waiting for ESP32 event",
                lastError = null,
            ))
            if (!eventMode && client === active) refreshInternal(includeRuntime = true, readDeviceDetails = false)
        } catch (error: Exception) {
            Log.e(TAG, "ESP32 rejected update key=$key value=$value", error)
            console.push(SessionConsoleKind.ERROR, error.message ?: "controller rejected update")
            publish(snapshot.copy(status = "ESP32 rejected the update", lastError = error.message))
        }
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
        if (profileId != null) writeParameter("active_weapon", profileId)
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

    private fun refreshInternal(
        includeRuntime: Boolean = true,
        readDeviceDetails: Boolean = true,
    ) {
        val active = client ?: return
        try {
            val params = active.hotParams()
            val runtime = if (includeRuntime) active.runtime() else snapshot.runtime
            val host = if (readDeviceDetails) active.hostStatus() else snapshot.host
            val capabilities = if (readDeviceDetails) active.capabilities() else snapshot.capabilities
            val firmware = if (firmwareAttempted) {
                snapshot.firmware
            } else {
                runCatching { active.loadProfileFirmware() }
                    .onSuccess { firmwareAttempted = true }
                    .onFailure { error ->
                        // Keep the rest of the controller snapshot usable, but
                        // do not permanently hide modules after one interrupted
                        // PMFW transfer. A later refresh may retry it.
                        firmwareAttempted = false
                        Log.e(TAG, "Controller PMFW read failed", error)
                    }
                    .getOrElse { snapshot.firmware }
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
                activeContext = runtime?.context ?: snapshot.activeContext,
                inputMode = runtime?.inputMode ?: snapshot.inputMode,
                lastError = null,
            ))
        } catch (error: Exception) {
            Log.e(TAG, "Controller read failed", error)
            console.push(SessionConsoleKind.ERROR, error.message ?: "controller read failed")
            publish(snapshot.copy(
                connected = false,
                synchronizing = false,
                status = "Controller read failed",
                lastError = error.message,
            ))
        }
    }

    private fun applyControllerEvent(event: ControllerEvent) {
        when (eventTracker.observe(event.bootId, event.sequence)) {
            SequenceObservation.GAP, SequenceObservation.BOOT_CHANGED -> {
                Log.w(TAG, "PM1 event gap detected; requesting a fresh snapshot")
                // Capture results are tokenized and self-contained; losing one
                // here would force the user to arm the bind again even though
                // the physical key reached the controller correctly.
                if (event is BindCaptureEvent && pendingCaptureToken == event.token) {
                    completePendingBindingCapture(Result.success(event.label))
                }
                if (eventMode && client != null) {
                    runCatching {
                        client?.resubscribeEvents()?.let { eventTracker.seed(it.first, it.second) }
                            ?: error("Controller rejected event resubscription")
                    }.onFailure { handleTransportError(it) }
                }
                return
            }
            SequenceObservation.DUPLICATE, SequenceObservation.STALE -> return
            SequenceObservation.FIRST, SequenceObservation.CONTIGUOUS -> Unit
        }
        when (event) {
            is RuntimeEvent -> publish(snapshot.copy(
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
            is ApexRuntimeEvent -> publish(snapshot.copy(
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
            is MetadataEvent -> {
                val contextChanged = event.context != snapshot.activeContext
                publish(snapshot.copy(
                    connected = true,
                    activeContext = event.context,
                    inputMode = event.inputMode,
                    params = if (contextChanged) emptyMap() else snapshot.params,
                    firmware = if (contextChanged || event.changed.contains("profiles", true)) null else snapshot.firmware,
                    apexRuntime = if (event.context == ControllerContext.APEX) snapshot.apexRuntime else null,
                    status = if (contextChanged) "Controller context changed" else "Controller metadata changed",
                ))
                if (contextChanged || event.changed.contains("context", true) ||
                    event.changed.contains("profiles", ignoreCase = true)) {
                    firmwareAttempted = false
                    refreshInternal(includeRuntime = false, readDeviceDetails = false)
                }
            }
            is RawControllerEvent -> Log.d(TAG, "PM1 event ${event.type}: ${event.fields}")
        }
    }

    private fun handleTransportError(error: Throwable) {
        if (client != null) {
            completePendingBindingCapture(Result.failure(error))
            publish(snapshot.copy(
                connected = false,
                synchronizing = false,
                status = "Controller event channel failed",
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

    @Synchronized
    private fun publish(next: DeviceSnapshot) {
        snapshot = next
        onChanged(next)
    }

    override fun close() {
        worker.execute { client?.close(); client = null }
        worker.shutdownNow()
    }

    private companion object {
        const val TAG = "Pm1DeviceRepository"
    }
}
