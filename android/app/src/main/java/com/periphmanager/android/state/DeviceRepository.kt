package com.periphmanager.android.state

import android.util.Log
import com.periphmanager.android.transport.Capabilities
import com.periphmanager.android.transport.HostStatus
import com.periphmanager.android.transport.Pm1Client
import com.periphmanager.android.transport.ProfileFirmware
import com.periphmanager.android.transport.RuntimeState
import java.io.Closeable
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.TimeUnit

data class DeviceSnapshot(
    val connected: Boolean = false,
    val transportLabel: String = "USB / CH343",
    val status: String = "Waiting for the controller",
    val runtime: RuntimeState? = null,
    val host: HostStatus? = null,
    val capabilities: Capabilities? = null,
    val params: Map<String, String> = emptyMap(),
    val firmware: ProfileFirmware? = null,
    val lastError: String? = null,
)

/** Owns background I/O and publishes only snapshots read from the ESP32. */
class DeviceRepository(private val onChanged: (DeviceSnapshot) -> Unit) : Closeable {
    private val worker: ScheduledExecutorService = Executors.newSingleThreadScheduledExecutor()
    private var client: Pm1Client? = null
    private var poll: ScheduledFuture<*>? = null
    private var firmwareAttempted = false
    private var snapshot = DeviceSnapshot()
    private var pendingProfileId: String? = null
    private var profileWriteScheduled = false

    fun attach(newClient: Pm1Client) {
        worker.execute {
            client?.close()
            client = newClient
            poll?.cancel(false)
            firmwareAttempted = false
            publish(snapshot.copy(connected = true, status = "Reading state from ESP32…", lastError = null))
            refreshInternal()
            // Keep the phone a view of the chip's live state.  A single
            // scheduled worker prevents a refresh from racing a write.
            schedulePoll()
        }
    }

    fun detach(message: String) {
        worker.execute {
            poll?.cancel(false)
            poll = null
            client?.close()
            client = null
            publish(DeviceSnapshot(status = message))
        }
    }

    fun refresh() = worker.execute { refreshInternal() }

    fun toggleMacro() = enqueueWrite {
        val current = snapshot.params["macro_enabled"]?.let { it == "1" }
            ?: snapshot.runtime?.macroEnabled
            ?: false
        writeParameter("macro_enabled", if (current) "0" else "1")
    }

    fun setParameter(key: String, value: String) = enqueueWrite { writeParameter(key, value) }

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
        poll?.cancel(false)
        poll = null
        synchronized(this) {
            pendingProfileId = profileId
            if (profileWriteScheduled) return
            profileWriteScheduled = true
        }
        worker.execute { drainProfileSelection() }
    }

    fun setProfileParameter(profileId: String, field: String, value: String) = enqueueWrite {
        // The ESP32 runtime stores the mutually-exclusive attachment choice
        // in the legacy `muzzle` field. Keep the Android presentation aligned
        // with desktop's separate Silencer / Muzzle boost controls while
        // writing the format understood by both firmware generations.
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
        try {
            val active = client ?: throw IllegalStateException("Controller is not connected")
            active.saveProfileFirmware(bytes)
            firmwareAttempted = false
            snapshot = snapshot.copy(firmware = null)
            refreshInternal()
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
        try {
            val active = client ?: throw IllegalStateException("Controller is not connected")
            active.saveDeviceArchive(bytes)
            refreshInternal()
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
        val active = client ?: return publish(snapshot.copy(status = "Controller is not connected"))
        try {
            active.setHotParam(key, value)
            // PARAM_OK is an authoritative acknowledgement from the ESP32.
            // Publish that confirmed field immediately instead of making the
            // user wait for a complete L/T/H/Q round trip. A full refresh is
            // queued shortly afterwards to pick up runtime/host changes.
            val nextRuntime = when (key) {
                "macro_enabled" -> snapshot.runtime?.copy(macroEnabled = value == "1")
                "active_weapon" -> snapshot.runtime?.copy(activeProfile = value)
                else -> snapshot.runtime
            }
            publish(snapshot.copy(
                connected = true,
                status = "Synchronized with ESP32",
                params = snapshot.params + (key to value),
                runtime = nextRuntime,
                lastError = null,
            ))
            if (key != "active_weapon") {
                worker.schedule({
                    if (client === active) refreshInternal(readDeviceDetails = false)
                }, FAST_REFRESH_DELAY_MS, TimeUnit.MILLISECONDS)
            }
        } catch (error: Exception) {
            Log.e(TAG, "ESP32 rejected update key=$key value=$value", error)
            publish(snapshot.copy(status = "ESP32 rejected the update", lastError = error.message))
        }
    }

    private fun enqueueWrite(action: () -> Unit) {
        // Do not leave a periodic poll ahead of a user command in the same
        // serial queue. The short post-write refresh keeps the snapshot fresh,
        // then polling is restarted for passive updates.
        poll?.cancel(false)
        poll = null
        worker.execute {
            action()
            schedulePoll()
        }
    }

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
        if (continueDraining) {
            worker.execute { drainProfileSelection() }
        } else {
            schedulePoll()
            worker.schedule({ if (client != null) refreshInternal(readDeviceDetails = false) }, FAST_REFRESH_DELAY_MS, TimeUnit.MILLISECONDS)
        }
    }

    private fun schedulePoll() {
        if (client == null || poll?.isCancelled == false) return
        poll = worker.scheduleWithFixedDelay(
            { refreshInternal(readDeviceDetails = false) },
            POLL_INTERVAL_MS,
            POLL_INTERVAL_MS,
            TimeUnit.MILLISECONDS,
        )
    }

    private fun profileKey(profileId: String, field: String): String =
        "w_${profileId.replace(' ', '_')}_$field"

    private fun refreshInternal(readDeviceDetails: Boolean = true) {
        val active = client ?: return
        try {
            // Read all authoritative state after every attach/refresh. No local
            // value is promoted until the chip confirms it.
            val params = active.hotParams()
            val runtime = active.runtime()
            val host = if (readDeviceDetails) active.hostStatus() else snapshot.host
            val capabilities = if (readDeviceDetails) active.capabilities() else snapshot.capabilities
            val firmware = if (firmwareAttempted) {
                snapshot.firmware
            } else {
                firmwareAttempted = true
                runCatching { active.loadProfileFirmware() }.getOrNull()
            }
            publish(snapshot.copy(
                connected = true,
                status = "Synchronized with ESP32",
                runtime = runtime,
                host = host,
                capabilities = capabilities,
                params = params,
                firmware = firmware,
                lastError = null,
            ))
        } catch (error: Exception) {
            Log.e(TAG, "Controller read failed", error)
            publish(snapshot.copy(connected = false, status = "Controller read failed", lastError = error.message))
        }
    }

    @Synchronized
    private fun publish(next: DeviceSnapshot) {
        snapshot = next
        onChanged(next)
    }

    override fun close() {
        poll?.cancel(false)
        worker.execute { client?.close(); client = null }
        worker.shutdownNow()
    }

    private companion object {
        const val TAG = "Pm1DeviceRepository"
        const val POLL_INTERVAL_MS = 1_500L
        const val FAST_REFRESH_DELAY_MS = 120L
    }
}
