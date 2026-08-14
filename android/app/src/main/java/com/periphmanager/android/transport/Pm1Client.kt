package com.periphmanager.android.transport

import com.hoho.android.usbserial.driver.UsbSerialPort
import com.periphmanager.android.state.GamepadMappingCodec
import com.periphmanager.android.state.GamepadMappingSnapshot
import com.periphmanager.android.state.GamepadMutation
import com.periphmanager.android.state.GamepadTargetId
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
class Pm1Client(private val port: Pm1Duplex) : Closeable {
    constructor(port: UsbSerialPort) : this(UsbPm1Duplex(port))

    val transportLabel: String get() = port.label
    private val isBle = port.label.equals("BLE", ignoreCase = true)
    private val responseTimeoutMs = if (isBle) BLE_RESPONSE_TIMEOUT_MS else USB_RESPONSE_TIMEOUT_MS
    private val writeTimeoutMs = if (isBle) BLE_WRITE_TIMEOUT_MS else USB_WRITE_TIMEOUT_MS
    private val backgroundIdleTimeouts = if (isBle) BLE_BACKGROUND_IDLE_TIMEOUTS else USB_BACKGROUND_IDLE_TIMEOUTS
    private val transferIdleTimeouts = if (isBle) BLE_TRANSFER_IDLE_TIMEOUTS else 0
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
    @Volatile private var console: SessionConsole? = null

    fun setConsole(next: SessionConsole) {
        console = next
    }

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
            // CH343/ESP32 keep running when the Android process is replaced.
            // A fresh token makes this a true stream barrier: an identical
            // response left by an older process cannot satisfy it.
            val streamToken = streamSyncToken()
            val streamResponse = requestLockedUntil(
                "$OP_BIND_CAPTURE_START $streamToken",
                MAX_STREAM_RESYNC_LINES,
                MAX_STREAM_IDLE_TIMEOUTS,
                resendOnIdle = true,
            ) { line ->
                line == "PM1 $OP_BIND_CAPTURE_START $streamToken" || line.startsWith("PM1 ERROR")
            }
            if (streamResponse != "PM1 $OP_BIND_CAPTURE_START $streamToken") {
                throw IOException("Controller rejected PM1 stream synchronization: $streamResponse")
            }
            val cancelResponse = requestLockedUntil(OP_BIND_CAPTURE_CANCEL) { line ->
                line == "PM1 $OP_BIND_CAPTURE_CANCEL" || line.startsWith("PM1 ERROR")
            }
            if (cancelResponse != "PM1 $OP_BIND_CAPTURE_CANCEL") {
                throw IOException("Controller rejected PM1 stream cleanup: $cancelResponse")
            }
            val response = requestLockedUntil(OP_EVENT_SUBSCRIBE) { line ->
                line.startsWith("PM1 EVENTS READY") || line.startsWith("PM1 ERROR")
            }
            if (!response.startsWith("PM1 EVENTS READY")) {
                console?.push(SessionConsoleKind.INFO, "controller event mode unavailable")
                return false
            }
            parseReadyCursor(response)?.let { eventTracker.seed(it.first, it.second) }
            console?.push(SessionConsoleKind.INFO, "event session synchronized")
            return true
        }
    }

    /** Re-subscribes after a sequence gap or a controller reboot. */
    @Throws(IOException::class)
    fun resubscribeEvents(): Pair<Int, Int>? = synchronized(commandLock) {
        val response = requestLockedUntil(OP_EVENT_SUBSCRIBE) { line ->
            line.startsWith("PM1 EVENTS READY") || line.startsWith("PM1 ERROR")
        }
        if (!response.startsWith("PM1 EVENTS READY")) return@synchronized null
        parseReadyCursor(response)?.also { eventTracker.seed(it.first, it.second) }
    }

    @Throws(IOException::class)
    fun ping(): String = requestExpected(OP_PING) { line ->
        line == "OK" || line == "OK_SAKURA_V2" || line.startsWith("PM1 ERROR")
    }

    /** The controller intentionally disconnects BLE instead of replying. */
    @Throws(IOException::class)
    fun resetBleOwner() = synchronized(commandLock) {
        check(!closed.get()) { "PM1 client is closed" }
        writeCommand(OP_BLE_OWNER_RESET)
    }

    @Throws(IOException::class)
    fun beginBindCapture(token: Long) {
        require(token in 1..0xffff_ffffL) { "Binding capture token must be nonzero UInt32" }
        val response = requestExpected("$OP_BIND_CAPTURE_START $token", resendOnIdle = false) { line ->
            line == "PM1 $OP_BIND_CAPTURE_START $token" || line.startsWith("PM1 ERROR")
        }
        if (response != "PM1 $OP_BIND_CAPTURE_START $token") {
            throw IOException("Controller rejected binding capture: $response")
        }
    }

    @Throws(IOException::class)
    fun cancelBindCapture() {
        val response = requestExpected(OP_BIND_CAPTURE_CANCEL) { line ->
            line == "PM1 $OP_BIND_CAPTURE_CANCEL" || line.startsWith("PM1 ERROR")
        }
        if (response != "PM1 $OP_BIND_CAPTURE_CANCEL") {
            throw IOException("Controller rejected binding capture cancel: $response")
        }
    }

    @Throws(IOException::class)
    fun gamepadMappingSnapshot(): GamepadMappingSnapshot {
        val response = requestExpected(OP_GAMEPAD_MAPPING_QUERY) { line ->
            line.startsWith("PM1 $OP_GAMEPAD_MAPPING_QUERY ") || line.startsWith("PM1 ERROR")
        }
        if (response.startsWith("PM1 ERROR")) {
            throw IOException("Controller rejected gamepad mapping query: $response")
        }
        return try {
            GamepadMappingCodec.decodeResponse(response)
        } catch (error: IllegalArgumentException) {
            throw IOException(error.message ?: "Invalid gamepad mapping snapshot")
        }
    }

    @Throws(IOException::class)
    fun mutateGamepadMapping(mutation: GamepadMutation): Long {
        val response = requestExpected(mutation.command(), resendOnIdle = false) { line ->
            line.startsWith("PM1 $OP_GAMEPAD_MAPPING_MUTATE ") || line.startsWith("PM1 ERROR")
        }
        if (response.startsWith("PM1 ERROR")) {
            throw IOException("Controller rejected gamepad mapping mutation: $response")
        }
        val fields = response.split(' ')
        val revision = fields.takeIf {
            it.size == 3 && it[0] == "PM1" && it[1] == OP_GAMEPAD_MAPPING_MUTATE
        }?.get(2)?.toLongOrNull()
        if (revision == null || revision !in 0..0xffff_ffffL) {
            throw IOException("Invalid gamepad mapping mutation response: $response")
        }
        return revision
    }

    @Throws(IOException::class)
    fun beginGamepadCapture(token: Long, target: GamepadTargetId) {
        require(token in 1..0xffff_ffffL) { "Gamepad capture token must be nonzero UInt32" }
        val command = "$OP_BIND_CAPTURE_START $token ${target.value}"
        val response = requestExpected(command, resendOnIdle = false) { line ->
            line == "PM1 $command" || line.startsWith("PM1 ERROR")
        }
        if (response != "PM1 $command") {
            throw IOException("Controller rejected gamepad capture: $response")
        }
    }

    @Throws(IOException::class)
    fun selectContext(context: ControllerContext) {
        val value = context.wireId.toString()
        val response = requestExpected("$OP_CONTEXT_SELECT $value") { line ->
            line == "PM1 PARAM_OK ctx $value" || line.startsWith("PM1 ERROR")
        }
        if (response != "PM1 PARAM_OK ctx $value") {
            throw IOException("Controller rejected context selection: $response")
        }
    }

    @Throws(IOException::class)
    fun selectInputMode(mode: ControllerInputMode) {
        val response = requestExpected("$OP_INPUT_MODE_SELECT ${mode.wireValue}") { line ->
            line == "PM1 PARAM_OK input_mode ${mode.wireValue}" || line.startsWith("PM1 ERROR")
        }
        if (response != "PM1 PARAM_OK input_mode ${mode.wireValue}") {
            throw IOException("Controller rejected input mode: $response")
        }
    }

    @Throws(IOException::class)
    fun runtime(): RuntimeState {
        val line = requestExpected("T") { value ->
            value.startsWith("PM1 RUNTIME ") || value.startsWith("PM1 ERROR")
        }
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
            context = if (fields["game"].equals("APEX", true)) ControllerContext.APEX else ControllerContext.RUST,
            inputMode = ControllerInputMode.from(fields["input"]),
        )
    }

    @Throws(IOException::class)
    fun hostStatus(): HostStatus {
        val line = requestExpected("H") { value ->
            value.startsWith("USBH STATUS ") || value.startsWith("PM1 ERROR")
        }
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
        val values = requestExpected("Q") { value ->
            value.startsWith("PM1 CAPS ") || value.startsWith("PM1 ERROR")
        }.split(' ')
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
    fun hotParams(): Map<String, String> = synchronized(commandLock) {
        // Reopening CH343 does not restart ESP32. The first bytes can therefore
        // be the tail of an event or response emitted for the previous host.
        val header = requestLockedUntil(
            "L",
            MAX_PARAM_LINES + MAX_COMMAND_RESYNC_LINES,
            backgroundIdleTimeouts,
            resendOnIdle = true,
        ) { line ->
            parameterCount(line) != null || line.startsWith("PM1 ERROR")
        }
        if (header.startsWith("PM1 ERROR")) throw IOException("Controller rejected parameter listing: $header")
        val expectedCount = parameterCount(header) ?: throw IOException("Invalid parameter count: $header")
        if (expectedCount < 0 || expectedCount > MAX_PARAM_LINES) throw IOException("Unsafe parameter count")
        val result = LinkedHashMap<String, String>()
        // Consume through the explicit END marker. Some older controller
        // builds under-count legacy NVS keys, and trusting the count would
        // leave a parameter line in the stream for the next T/H/Q command.
        while (true) {
            val line = readSessionLineLocked()
            if (line == "PM1 PARAMS END") break
            val separator = line.indexOf(' ')
            if (separator <= 0) throw IOException("Malformed parameter line: $line")
            result[line.substring(0, separator)] = line.substring(separator + 1)
            if (result.size > MAX_PARAM_LINES) throw IOException("Too many parameter lines")
        }
        return@synchronized result
    }

    @Throws(IOException::class)
    fun setHotParam(key: String, value: String) {
        val response = requestExpected("S $key $value") { line ->
            line == "PM1 PARAM_OK $key" || line.startsWith("PM1 ERROR")
        }
        if (response != "PM1 PARAM_OK $key") {
            console?.push(SessionConsoleKind.WARN, "controller rejected field $key")
            throw IOException("ESP32 rejected $key: $response")
        }
    }

    fun loadProfileFirmware(progress: (Int, Int) -> Unit = { _, _ -> }): ProfileFirmware? = synchronized(commandLock) {
        val header = requestLockedUntil(
            "F",
            MAX_STREAM_RESYNC_LINES,
            backgroundIdleTimeouts,
            resendOnIdle = true,
        ) { line ->
            line == "PM1 FW_EMPTY" || line.startsWith("PM1 FWDATA ") || line.startsWith("PM1 ERROR")
        }
        if (header == "PM1 FW_EMPTY") return@synchronized null
        val fields = header.split(' ')
        if (fields.size != 4 || fields[0] != "PM1" || fields[1] != "FWDATA") {
            throw IOException("Unexpected profile firmware header: $header")
        }
        val expectedLength = fields[2].toIntOrNull() ?: throw IOException("Invalid profile firmware length")
        val expectedCrc = fields[3].toLongOrNull() ?: throw IOException("Invalid profile firmware CRC")
        val bytes = readTransferLocked("FWEND", "F ", expectedLength, progress)
        verifyCrc(bytes, expectedCrc, "profile firmware")
        return@synchronized try {
            ProfileFirmwareParser.parse(bytes)
        } catch (error: IllegalArgumentException) {
            throw IOException(error.message ?: "Invalid profile firmware")
        }
    }

    fun saveProfileFirmware(bytes: ByteArray, progress: (Int, Int) -> Unit = { _, _ -> }) = synchronized(commandLock) {
        require(bytes.isNotEmpty()) { "Profile firmware is empty" }
        ProfileFirmwareParser.parse(bytes)
        val crc = crc32(bytes)
        val ready = requestLocked("U ${bytes.size} $crc")
        if (!ready.startsWith("PM1 FW_READY")) throw IOException("ESP32 rejected profile firmware: $ready")
        writeTransferLocked(bytes, "X", "PM1 FW_NEXT", progress)
        val saved = requestLocked("Y")
        if (saved != "PM1 FW_SAVED ${bytes.size} $crc") throw IOException("ESP32 did not confirm firmware save: $saved")
    }

    fun loadDeviceArchive(progress: (Int, Int) -> Unit = { _, _ -> }): ByteArray? = synchronized(commandLock) {
        val header = requestLocked("G")
        if (header == "PM1 EMPTY") return@synchronized null
        val fields = header.split(' ')
        if (fields.size != 4 || fields[0] != "PM1" || fields[1] != "DATA") {
            throw IOException("Unexpected archive header: $header")
        }
        val expectedLength = fields[2].toIntOrNull() ?: throw IOException("Invalid archive length")
        val expectedCrc = fields[3].toLongOrNull() ?: throw IOException("Invalid archive CRC")
        val bytes = readTransferLocked("END", "D ", expectedLength, progress)
        verifyCrc(bytes, expectedCrc, "device archive")
        return@synchronized bytes
    }

    fun saveDeviceArchive(bytes: ByteArray, progress: (Int, Int) -> Unit = { _, _ -> }) = synchronized(commandLock) {
        require(bytes.isNotEmpty()) { "Device archive is empty" }
        val crc = crc32(bytes)
        val ready = requestLocked("W ${bytes.size} $crc")
        if (!ready.startsWith("PM1 READY")) throw IOException("ESP32 rejected archive: $ready")
        writeTransferLocked(bytes, "D", "PM1 NEXT", progress)
        val saved = requestLocked("E")
        if (saved != "PM1 SAVED ${bytes.size} $crc") throw IOException("ESP32 did not confirm archive save: $saved")
    }

    @Throws(IOException::class)
    private fun requestExpected(
        command: String,
        resendOnIdle: Boolean = true,
        accepts: (String) -> Boolean,
    ): String = synchronized(commandLock) {
        requestLockedUntil(
            command,
            MAX_STREAM_RESYNC_LINES,
            backgroundIdleTimeouts,
            resendOnIdle,
            accepts,
        )
    }

    private fun requestLocked(command: String): String {
        return timedCommand(command) {
            check(!closed.get()) { "PM1 client is closed" }
            writeCommand(command)
            readSessionLineLocked().also { logResponse(it) }
        }
    }

    private fun requestLockedUntil(
        command: String,
        maxDiscardedLines: Int = MAX_COMMAND_RESYNC_LINES,
        maxIdleTimeouts: Int = 0,
        resendOnIdle: Boolean = false,
        accepts: (String) -> Boolean,
    ): String {
        return timedCommand(command) {
            check(!closed.get()) { "PM1 client is closed" }
            writeCommand(command)
            var discarded = 0
            var idleTimeouts = 0
            while (discarded <= maxDiscardedLines) {
                val line = try {
                    readSessionLineLocked()
                } catch (error: IOException) {
                    if (error.message == READ_TIMEOUT_MESSAGE && idleTimeouts < maxIdleTimeouts) {
                        ++idleTimeouts
                        if (resendOnIdle) {
                            writeCommand(command, retry = true)
                        }
                        continue
                    }
                    throw error
                }
                if (accepts(line)) {
                    if (discarded > 0 || idleTimeouts > 0) {
                        console?.push(
                            SessionConsoleKind.INFO,
                            "stream recovered after $discarded stale line(s) and $idleTimeouts idle interval(s)",
                        )
                    }
                    logResponse(line)
                    return@timedCommand line
                }
                ++discarded
            }
            throw IOException("Could not synchronize the PM1 command stream")
        }
    }

    private inline fun <T> timedCommand(command: String, action: () -> T): T {
        val startedNanos = System.nanoTime()
        val opcode = command.trimStart().substringBefore(' ').ifEmpty { "?" }
        return try {
            action().also {
                val elapsedMs = (System.nanoTime() - startedNanos).coerceAtLeast(0L) / 1_000_000L
                console?.push(SessionConsoleKind.INFO, "$opcode completed in $elapsedMs ms")
            }
        } catch (error: Exception) {
            val elapsedMs = (System.nanoTime() - startedNanos).coerceAtLeast(0L) / 1_000_000L
            console?.push(SessionConsoleKind.WARN, "$opcode failed in $elapsedMs ms")
            throw error
        }
    }

    /**
     * Once event mode starts, readerLoop is the only code allowed to touch the
     * USB input stream and pendingBytes. Multi-line replies are consumed from
     * its response queue while their caller holds commandLock.
     */
    private fun readSessionLineLocked(): String =
        if (readerRunning.get()) takeResponseLine() else readProtocolLine()

    private fun writeTransferLocked(bytes: ByteArray, command: String, responsePrefix: String, progress: (Int, Int) -> Unit) {
        var completed = 0
        progress(0, bytes.size)
        var offset = 0
        while (offset < bytes.size) {
            val end = minOf(offset + CHUNK_RAW_BYTES, bytes.size)
            val chunk = bytes.copyOfRange(offset, end)
            val response = requestLocked("$command ${PmBase64.encode(chunk)}")
            if (!response.startsWith(responsePrefix)) throw IOException("Unexpected transfer response: $response")
            completed += chunk.size
            progress(completed, bytes.size)
            offset = end
        }
    }

    private fun readTransferLocked(endMarker: String, prefix: String, expectedLength: Int, progress: (Int, Int) -> Unit = { _, _ -> }): ByteArray {
        require(expectedLength >= 0 && expectedLength <= MAX_TRANSFER_BYTES) { "Transfer length is unsafe: $expectedLength" }
        val output = ByteArrayOutputStream(expectedLength)
        progress(0, expectedLength)
        var idleTimeouts = 0
        while (true) {
            val line = try {
                readSessionLineLocked()
            } catch (error: IOException) {
                if (error.message == READ_TIMEOUT_MESSAGE && idleTimeouts < transferIdleTimeouts) {
                    ++idleTimeouts
                    console?.push(SessionConsoleKind.INFO, "BLE transfer is still waiting for the controller")
                    continue
                }
                throw error
            }
            idleTimeouts = 0
            if (line == "PM1 $endMarker") break
            if (!line.startsWith(prefix)) throw IOException("Unexpected transfer line: $line")
            val encoded = line.removePrefix(prefix)
            val decoded = try {
                PmBase64.decode(encoded)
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
        val deadline = System.nanoTime() + responseTimeoutMs * 1_000_000L
        while (System.nanoTime() < deadline) {
            val remaining = deadline - System.nanoTime()
            val line = responseLines.poll(remaining.coerceAtLeast(1L), TimeUnit.NANOSECONDS)
                ?: throw IOException(READ_TIMEOUT_MESSAGE)
            if (!isEspLogLine(line)) return line
        }
        throw IOException(READ_TIMEOUT_MESSAGE)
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
                    if (error.message == READ_TIMEOUT_MESSAGE) continue
                    throw error
                }
                if (line.startsWith("PM1 EVENT ")) {
                    val event = runCatching { ControllerEventParser.parse(line) }
                        .onFailure { console?.push(SessionConsoleKind.WARN, "invalid controller event") }
                        .getOrNull() ?: continue
                    when (eventTracker.observe(event.bootId, event.sequence)) {
                        SequenceObservation.GAP,
                        SequenceObservation.BOOT_CHANGED ->
                            console?.push(SessionConsoleKind.WARN, "event cursor requires resync")
                        else -> Unit
                    }
                    runCatching { eventListener?.invoke(event) }
                        .onFailure { console?.push(SessionConsoleKind.ERROR, "event listener failed") }
                    sendEventAck(event)
                } else {
                    responseLines.put(line)
                }
            }
        } catch (error: Throwable) {
            if (!closed.get() && readerRunning.get()) {
                console?.push(SessionConsoleKind.ERROR, error.message ?: "event reader stopped")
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
                    val command = "$OP_EVENT_ACK ${event.bootId} ${event.sequence}\n"
                    port.write(command.toByteArray(StandardCharsets.UTF_8), writeTimeoutMs)
                }.onFailure { console?.push(SessionConsoleKind.WARN, "unable to acknowledge event") }
            }
        }
    }

    private fun writeCommand(command: String, retry: Boolean = false) {
        val trimmed = command.trimEnd()
        val opcode = trimmed.substringBefore(' ')
        val summary = when (opcode) {
            "D", "X" -> "$opcode <chunk>"
            "S" -> "$opcode <field>"
            else -> if (trimmed.length <= 80) trimmed else "$opcode <${trimmed.length} bytes>"
        }
        console?.push(SessionConsoleKind.TX, if (retry) "$summary (retry)" else summary)
        port.write((trimmed + "\n").toByteArray(StandardCharsets.UTF_8), writeTimeoutMs)
    }

    private fun logResponse(line: String) {
        val safe = when {
            line.length > 240 -> line.substringBefore(' ') + " <${line.length} bytes>"
            else -> line
        }
        console?.push(SessionConsoleKind.RX, safe)
    }

    private fun parseReadyCursor(line: String): Pair<Int, Int>? {
        if (!line.startsWith("PM1 EVENTS READY")) return null
        val fields = line.split(Regex("\\s+"))
        val boot = fields.firstOrNull { it.startsWith("boot=") }?.substringAfter('=')?.toIntOrNull() ?: return null
        val sequence = fields.firstOrNull { it.startsWith("seq=") }?.substringAfter('=')?.toIntOrNull() ?: return null
        return boot to sequence
    }

    private fun streamSyncToken(): Long {
        val token = System.nanoTime() and 0xffff_ffffL
        return if (token == 0L) 1L else token
    }

    private fun parameterCount(line: String): Int? {
        if (!line.startsWith("PM1 PARAMS ")) return null
        return line.removePrefix("PM1 PARAMS ").trim().toIntOrNull()
    }

    private fun isEspLogLine(line: String): Boolean {
        val plain = line.replace(ANSI_COLOR, "")
        return plain.matches(ESP_LOG_LINE)
    }

    @Throws(IOException::class)
    private fun readLine(): String {
        val deadline = System.nanoTime() + responseTimeoutMs * 1_000_000L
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
        throw IOException(READ_TIMEOUT_MESSAGE)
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
        // Opaque wire opcode table. Meanings live only in client/controller source.
        private const val OP_PING = "P"
        private const val OP_EVENT_SUBSCRIBE = "QS"
        private const val OP_EVENT_ACK = "QX"
        private const val OP_BIND_CAPTURE_START = "ZD"
        private const val OP_BIND_CAPTURE_CANCEL = "ZF"
        private const val OP_GAMEPAD_MAPPING_QUERY = "ZJ"
        private const val OP_GAMEPAD_MAPPING_MUTATE = "ZK"
        private const val OP_BLE_OWNER_RESET = BleIds.OWNER_RESET_OPCODE
        private const val OP_CONTEXT_SELECT = "RT"
        private const val OP_INPUT_MODE_SELECT = "RV"
        private const val READ_TIMEOUT_MS = 250
        // Full state listing is deliberately yielded by ESP32 so physical HID
        // keeps priority. Allow that background operation to finish.
        private const val USB_RESPONSE_TIMEOUT_MS = 5_000L
        private const val BLE_RESPONSE_TIMEOUT_MS = 12_000L
        private const val USB_WRITE_TIMEOUT_MS = 3_000
        private const val BLE_WRITE_TIMEOUT_MS = 8_000
        // ESP32 PM1 event frames may be just under 1024 bytes. Keep a finite
        // corruption guard without rejecting a valid controller frame.
        private const val MAX_LINE_BYTES = 2048
        private const val CHUNK_RAW_BYTES = 180
        private const val MAX_TRANSFER_BYTES = 3_500_000
        private const val MAX_PARAM_LINES = 2048
        private const val MAX_COMMAND_RESYNC_LINES = 64
        private const val MAX_STREAM_RESYNC_LINES = MAX_TRANSFER_BYTES / CHUNK_RAW_BYTES + MAX_PARAM_LINES + 128
        private const val MAX_STREAM_IDLE_TIMEOUTS = 6
        private const val USB_BACKGROUND_IDLE_TIMEOUTS = 2
        private const val BLE_BACKGROUND_IDLE_TIMEOUTS = 3
        private const val BLE_TRANSFER_IDLE_TIMEOUTS = 2
        private const val MAX_INTERLEAVED_LOG_LINES = 32
        private const val READ_TIMEOUT_MESSAGE = "ESP32 did not answer in time"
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
    val context: ControllerContext = ControllerContext.RUST,
    val inputMode: ControllerInputMode = ControllerInputMode.MOUSE,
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
