package com.periphmanager.android.transport

import android.util.Base64
import android.util.Log
import com.hoho.android.usbserial.driver.UsbSerialPort
import java.io.ByteArrayOutputStream
import java.io.Closeable
import java.io.IOException
import java.nio.charset.StandardCharsets
import java.util.LinkedHashMap
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.zip.CRC32

/**
 * Small, synchronous PM1 client.  A single worker owns this object, so one
 * request is always completely consumed before the next command is written.
 * The ESP32 response is the authority; this class deliberately has no local
 * persistence layer.
 */
class Pm1Client(private val port: UsbSerialPort) : Closeable {
    private val readBuffer = ByteArray(512)
    // UsbSerialPort.read() is allowed to return a whole burst. Keep bytes
    // after the first newline so a multi-line `L` reply is not truncated.
    private val pendingBytes = ByteArrayOutputStream(512)
    private val commandLock = Any()
    private val responseLines = LinkedBlockingQueue<String>()
    private val readerExecutor: ExecutorService = Executors.newSingleThreadExecutor { runnable ->
        Thread(runnable, "pm1-event-reader").apply { isDaemon = true }
    }
    private val ackExecutor: ExecutorService = Executors.newSingleThreadExecutor { runnable ->
        Thread(runnable, "pm1-event-ack").apply { isDaemon = true }
    }
    private val readerRunning = AtomicBoolean(false)
    private val closed = AtomicBoolean(false)
    private var eventListener: ((ControllerEvent) -> Unit)? = null
    private var transportErrorListener: ((Throwable) -> Unit)? = null
    private var eventTracker = EventSequenceTracker()

    /**
     * Starts the one long-lived reader and subscribes to ESP32 events.  The
     * response queue still belongs to the serialized command path, so event
     * frames can arrive while a profile/archive command is in flight without
     * being mistaken for that command's reply.
     */
    @Throws(IOException::class)
    fun startEventSession(
        listener: (ControllerEvent) -> Unit,
        onTransportError: (Throwable) -> Unit = {},
    ): Boolean {
        synchronized(commandLock) {
            eventListener = listener
            transportErrorListener = onTransportError
            if (readerRunning.compareAndSet(false, true)) {
                readerExecutor.execute { readerLoop() }
            }
            val response = requestLocked("SUBSCRIBE EVENTS")
            if (!response.startsWith("PM1 EVENTS READY")) {
                Log.i(TAG, "Controller does not support event mode: $response")
                return false
            }
            parseReadyCursor(response)?.let { eventTracker.seedIfEmpty(it.first, it.second) }
            return true
        }
    }

    /** Re-subscribes after a sequence gap or a controller reboot. */
    @Throws(IOException::class)
    fun resubscribeEvents(): Boolean = synchronized(commandLock) {
        val response = requestLocked("SUBSCRIBE EVENTS")
        parseReadyCursor(response)?.let { eventTracker.seedIfEmpty(it.first, it.second) }
        response.startsWith("PM1 EVENTS READY")
    }

    @Throws(IOException::class)
    fun ping(): String = request("P")

    @Throws(IOException::class)
    fun runtime(): RuntimeState {
        val line = request("T")
        if (!line.startsWith("PM1 RUNTIME ")) throw IOException("Unexpected runtime reply: $line")
        val fields = line.removePrefix("PM1 RUNTIME ").split(' ')
            .filter { it.contains('=') }
            .associate { it.substringBefore('=') to it.substringAfter('=') }
        return RuntimeState(
            macroEnabled = fields["enabled"] == "1",
            streaming = fields["streaming"] == "1",
            activeProfile = line.substringAfter("active=", "").substringBefore(" crouch=")
                .trim()
                .ifEmpty { "—" },
            crouching = fields["crouch"] == "1",
            keyboardCrouch = fields["k_crouch"] == "1",
            keyboardAds = fields["k_ads"] == "1",
        )
    }

    @Throws(IOException::class)
    fun hostStatus(): HostStatus {
        val line = request("H")
        if (!line.startsWith("USBH STATUS ")) throw IOException("Unexpected host reply: $line")
        val fields = line.removePrefix("USBH STATUS ").split(' ')
            .filter { it.contains('=') }
            .associate { it.substringBefore('=') to it.substringAfter('=') }
        return HostStatus(
            ready = fields["ready"] == "1",
            mouseActive = fields["active"] == "1",
            address = fields["addr"]?.toIntOrNull() ?: 0,
            interfaceNumber = fields["iface"]?.toIntOrNull() ?: 0,
            buttonCount = fields["buttons"]?.toIntOrNull() ?: 0,
            eventCount = fields["events"]?.toLongOrNull() ?: 0,
        )
    }

    @Throws(IOException::class)
    fun capabilities(): Capabilities {
        val values = request("Q").split(' ')
        if (values.size != 6 || values[0] != "PM1" || values[1] != "CAPS") {
            throw IOException("Unexpected capability reply: ${values.joinToString(" ")}")
        }
        return Capabilities(
            totalBytes = values[2].toLongOrNull() ?: 0,
            freeBytes = values[3].toLongOrNull() ?: 0,
            activeBytes = values[4].toLongOrNull() ?: 0,
            activeCrc = values[5].toLongOrNull() ?: 0,
        )
    }

    @Throws(IOException::class)
    fun hotParams(): Map<String, String> {
        var header = request("L")
        // A controller reset can leave a tail of the previous multi-line L
        // response in the CDC FIFO. Resynchronise on the next framed header
        // instead of presenting that tail as a fatal protocol error.
        var discarded = 0
        var announcedCount: Int? = null
        while (announcedCount == null) {
            if (header.startsWith("PM1 PARAMS ")) {
                announcedCount = header.trim().split(Regex("\\s+")).getOrNull(2)?.toIntOrNull()
            }
            if (announcedCount != null) break
            if (++discarded > MAX_PARAM_RESYNC_LINES) throw IOException("Could not resynchronize parameter stream: $header")
            header = readProtocolLine()
        }
        val parts = header.trim().split(Regex("\\s+"))
        if (parts.size != 3 || parts[0] != "PM1" || parts[1] != "PARAMS") {
            throw IOException("Unexpected parameter header: $header")
        }
        val expectedCount = announcedCount!!
        if (expectedCount < 0 || expectedCount > MAX_PARAM_LINES) throw IOException("Unsafe parameter count")
        val result = LinkedHashMap<String, String>()
        // Consume through the explicit END marker. Some older controller
        // builds under-count legacy NVS keys, and trusting the count would
        // leave a parameter line in the stream for the next T/H/Q command.
        while (true) {
            val line = readProtocolLine()
            if (line == "PM1 PARAMS END") break
            val separator = line.indexOf(' ')
            if (separator <= 0) throw IOException("Malformed parameter line: $line")
            result[line.substring(0, separator)] = line.substring(separator + 1)
            if (result.size > MAX_PARAM_LINES) throw IOException("Too many parameter lines")
        }
        return result
    }

    @Throws(IOException::class)
    fun setHotParam(key: String, value: String) {
        val response = request("S $key $value")
        if (response != "PM1 PARAM_OK $key") {
            Log.w(TAG, "Unexpected PM1 response for S $key: [$response]")
            throw IOException("ESP32 rejected $key: $response")
        }
    }

    fun loadProfileFirmware(): ProfileFirmware? {
        val header = request("F")
        if (header == "PM1 FW_EMPTY") return null
        val fields = header.split(' ')
        if (fields.size != 4 || fields[0] != "PM1" || fields[1] != "FWDATA") {
            throw IOException("Unexpected profile firmware header: $header")
        }
        val expectedLength = fields[2].toIntOrNull() ?: throw IOException("Invalid profile firmware length")
        val expectedCrc = fields[3].toLongOrNull() ?: throw IOException("Invalid profile firmware CRC")
        val bytes = readTransfer("FWEND", "F ", expectedLength)
        verifyCrc(bytes, expectedCrc, "profile firmware")
        return try {
            ProfileFirmwareParser.parse(bytes)
        } catch (error: IllegalArgumentException) {
            throw IOException(error.message ?: "Invalid profile firmware")
        }
    }

    fun saveProfileFirmware(bytes: ByteArray, progress: (Int, Int) -> Unit = { _, _ -> }) {
        require(bytes.isNotEmpty()) { "Profile firmware is empty" }
        ProfileFirmwareParser.parse(bytes)
        val crc = crc32(bytes)
        val ready = request("U ${bytes.size} $crc")
        if (!ready.startsWith("PM1 FW_READY")) throw IOException("ESP32 rejected profile firmware: $ready")
        writeTransfer(bytes, "X", "PM1 FW_NEXT", progress)
        val saved = request("Y")
        if (saved != "PM1 FW_SAVED ${bytes.size} $crc") throw IOException("ESP32 did not confirm firmware save: $saved")
    }

    fun loadDeviceArchive(progress: (Int, Int) -> Unit = { _, _ -> }): ByteArray? {
        val header = request("G")
        if (header == "PM1 EMPTY") return null
        val fields = header.split(' ')
        if (fields.size != 4 || fields[0] != "PM1" || fields[1] != "DATA") {
            throw IOException("Unexpected archive header: $header")
        }
        val expectedLength = fields[2].toIntOrNull() ?: throw IOException("Invalid archive length")
        val expectedCrc = fields[3].toLongOrNull() ?: throw IOException("Invalid archive CRC")
        val bytes = readTransfer("END", "D ", expectedLength, progress)
        verifyCrc(bytes, expectedCrc, "device archive")
        return bytes
    }

    fun saveDeviceArchive(bytes: ByteArray, progress: (Int, Int) -> Unit = { _, _ -> }) {
        require(bytes.isNotEmpty()) { "Device archive is empty" }
        val crc = crc32(bytes)
        val ready = request("W ${bytes.size} $crc")
        if (!ready.startsWith("PM1 READY")) throw IOException("ESP32 rejected archive: $ready")
        writeTransfer(bytes, "D", "PM1 NEXT", progress)
        val saved = request("E")
        if (saved != "PM1 SAVED ${bytes.size} $crc") throw IOException("ESP32 did not confirm archive save: $saved")
    }

    @Throws(IOException::class)
    private fun request(command: String): String = synchronized(commandLock) {
        requestLocked(command)
    }

    private fun requestLocked(command: String): String {
        check(!closed.get()) { "PM1 client is closed" }
        port.write((command.trimEnd() + "\n").toByteArray(StandardCharsets.UTF_8), WRITE_TIMEOUT_MS)
        return if (readerRunning.get()) takeResponseLine() else readProtocolLine()
    }

    private fun writeTransfer(bytes: ByteArray, command: String, responsePrefix: String, progress: (Int, Int) -> Unit) {
        var completed = 0
        progress(0, bytes.size)
        var offset = 0
        while (offset < bytes.size) {
            val end = minOf(offset + CHUNK_RAW_BYTES, bytes.size)
            val chunk = bytes.copyOfRange(offset, end)
            val response = request("$command ${Base64.encodeToString(chunk, Base64.NO_WRAP)}")
            if (!response.startsWith(responsePrefix)) throw IOException("Unexpected transfer response: $response")
            completed += chunk.size
            progress(completed, bytes.size)
            offset = end
        }
    }

    private fun readTransfer(endMarker: String, prefix: String, expectedLength: Int, progress: (Int, Int) -> Unit = { _, _ -> }): ByteArray {
        require(expectedLength >= 0 && expectedLength <= MAX_TRANSFER_BYTES) { "Transfer length is unsafe: $expectedLength" }
        val output = ByteArrayOutputStream(expectedLength)
        progress(0, expectedLength)
        while (true) {
            val line = readProtocolLine()
            if (line == "PM1 $endMarker") break
            if (!line.startsWith(prefix)) throw IOException("Unexpected transfer line: $line")
            val encoded = line.removePrefix(prefix)
            val decoded = try {
                Base64.decode(encoded, Base64.DEFAULT)
            } catch (error: IllegalArgumentException) {
                throw IOException("Invalid base64 transfer chunk", error)
            }
            if (output.size() + decoded.size > expectedLength) throw IOException("Transfer exceeds announced length")
            output.write(decoded)
            progress(output.size(), expectedLength)
        }
        if (output.size() != expectedLength) throw IOException("Transfer length mismatch: ${output.size()} / $expectedLength")
        return output.toByteArray()
    }

    private fun verifyCrc(bytes: ByteArray, expected: Long, label: String) {
        val actual = crc32(bytes)
        if (actual != expected) throw IOException("$label CRC mismatch: $actual / $expected")
    }

    /** ESP-IDF diagnostics can share the CH343 stream with PM1 replies. */
    @Throws(IOException::class)
    private fun readProtocolLine(): String {
        repeat(MAX_INTERLEAVED_LOG_LINES) {
            val line = readLine()
            if (!isEspLogLine(line)) return line
        }
        throw IOException("ESP32 produced too many diagnostic lines without a PM1 reply")
    }

    private fun takeResponseLine(): String {
        val deadline = System.nanoTime() + RESPONSE_TIMEOUT_MS * 1_000_000L
        while (System.nanoTime() < deadline) {
            val remaining = deadline - System.nanoTime()
            val line = responseLines.poll(remaining.coerceAtLeast(1L), TimeUnit.NANOSECONDS)
                ?: throw IOException("ESP32 did not answer in time")
            if (!isEspLogLine(line)) return line
        }
        throw IOException("ESP32 did not answer in time")
    }

    private fun readerLoop() {
        try {
            while (readerRunning.get() && !closed.get()) {
                val line = try {
                    readLine()
                } catch (error: IOException) {
                    // readLine has a finite deadline so a healthy but idle
                    // controller simply wakes periodically without a busy
                    // loop.  Transport exceptions after close are expected.
                    if (closed.get() || !readerRunning.get()) break
                    if (error.message == "ESP32 did not answer in time") continue
                    throw error
                }
                if (line.startsWith("PM1 EVENT ")) {
                    val event = runCatching { ControllerEventParser.parse(line) }
                        .onFailure { Log.w(TAG, "Invalid controller event: $line", it) }
                        .getOrNull() ?: continue
                    when (eventTracker.observe(event.bootId, event.sequence)) {
                        SequenceObservation.GAP,
                        SequenceObservation.BOOT_CHANGED ->
                            Log.w(TAG, "PM1 event cursor requires resync: ${event.bootId}/${event.sequence}")
                        else -> Unit
                    }
                    runCatching { eventListener?.invoke(event) }
                        .onFailure { Log.e(TAG, "Event listener failed", it) }
                    sendEventAck(event)
                } else {
                    responseLines.put(line)
                }
            }
        } catch (error: Throwable) {
            if (!closed.get() && readerRunning.get()) {
                Log.e(TAG, "PM1 event reader stopped", error)
                runCatching { transportErrorListener?.invoke(error) }
            }
        } finally {
            readerRunning.set(false)
        }
    }

    private fun sendEventAck(event: ControllerEvent) {
        // Never hold the reader behind a command writer.  An unsolicited
        // event may arrive immediately before a command response; waiting for
        // the writer lock here would deadlock the response waiter. ACKs have
        // their own serialized writer and are fire-and-forget.
        ackExecutor.execute {
            synchronized(commandLock) {
                if (closed.get()) return@synchronized
                runCatching {
                    val command = "EVENT ACK ${event.bootId} ${event.sequence}\n"
                    port.write(command.toByteArray(StandardCharsets.UTF_8), WRITE_TIMEOUT_MS)
                }.onFailure { Log.w(TAG, "Unable to ACK PM1 event", it) }
            }
        }
    }

    private fun parseReadyCursor(line: String): Pair<Int, Int>? {
        if (!line.startsWith("PM1 EVENTS READY")) return null
        val fields = line.split(Regex("\\s+"))
        val boot = fields.firstOrNull { it.startsWith("boot=") }?.substringAfter('=')?.toIntOrNull() ?: return null
        val sequence = fields.firstOrNull { it.startsWith("seq=") }?.substringAfter('=')?.toIntOrNull() ?: return null
        return boot to sequence
    }

    private fun isEspLogLine(line: String): Boolean {
        val plain = line.replace(ANSI_COLOR, "")
        return plain.matches(ESP_LOG_LINE)
    }

    @Throws(IOException::class)
    private fun readLine(): String {
        val deadline = System.nanoTime() + RESPONSE_TIMEOUT_MS * 1_000_000L
        while (System.nanoTime() < deadline) {
            val pending = pendingBytes.toByteArray()
            val newline = pending.indexOf('\n'.code.toByte())
            if (newline >= 0) {
                val lineBytes = pending.copyOfRange(0, newline)
                val rest = pending.copyOfRange(newline + 1, pending.size)
                pendingBytes.reset()
                pendingBytes.write(rest)
                val line = String(lineBytes, StandardCharsets.UTF_8).trimEnd('\r')
                if (line.isNotEmpty()) return line
                continue
            }
            if (pendingBytes.size() >= MAX_LINE_BYTES) {
                throw IOException("ESP32 response is too long")
            }
            val count = port.read(readBuffer, READ_TIMEOUT_MS)
            if (count > 0) pendingBytes.write(readBuffer, 0, count)
        }
        throw IOException("ESP32 did not answer in time")
    }

    override fun close() {
        if (!closed.compareAndSet(false, true)) return
        readerRunning.set(false)
        runCatching { port.close() }
        readerExecutor.shutdownNow()
        ackExecutor.shutdownNow()
        responseLines.clear()
    }

    companion object {
        private const val TAG = "Pm1Client"
        private const val READ_TIMEOUT_MS = 250
        private const val RESPONSE_TIMEOUT_MS = 3_000L
        private const val WRITE_TIMEOUT_MS = 3_000
        private const val MAX_LINE_BYTES = 512
        private const val CHUNK_RAW_BYTES = 180
        private const val MAX_TRANSFER_BYTES = 3_500_000
        private const val MAX_PARAM_LINES = 2048
        private const val MAX_PARAM_RESYNC_LINES = 512
        private const val MAX_INTERLEAVED_LOG_LINES = 32
        private val ANSI_COLOR = Regex("\\u001B\\[[;\\d]*m")
        private val ESP_LOG_LINE = Regex("[IEWDV]\\s+\\(\\d+\\)\\s+[^:]+:.*")

        private fun crc32(bytes: ByteArray): Long = CRC32().apply { update(bytes) }.value
    }
}

data class RuntimeState(
    val macroEnabled: Boolean,
    val streaming: Boolean,
    val activeProfile: String,
    val crouching: Boolean,
    val keyboardCrouch: Boolean,
    val keyboardAds: Boolean,
)

data class HostStatus(
    val ready: Boolean,
    val mouseActive: Boolean,
    val address: Int,
    val interfaceNumber: Int,
    val buttonCount: Int,
    val eventCount: Long,
)

data class Capabilities(
    val totalBytes: Long,
    val freeBytes: Long,
    val activeBytes: Long,
    val activeCrc: Long,
)
