package com.periphmanager.android.transport

import com.periphmanager.android.state.DeviceRepository
import com.periphmanager.android.state.DeviceSnapshot
import com.periphmanager.android.state.ControllerArchiveCodec
import com.periphmanager.android.state.ControllerMethodVault
import com.periphmanager.android.state.ControllerProfileEditor
import com.periphmanager.android.state.GamepadMappingEntry
import com.periphmanager.android.state.GamepadMutation
import com.periphmanager.android.state.GamepadSourceId
import com.periphmanager.android.state.GamepadTargetId
import java.io.ByteArrayOutputStream
import java.io.Closeable
import java.nio.charset.StandardCharsets
import java.util.Base64
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.zip.CRC32
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class Pm1BleContractTest {
    @Test
    fun fragmentedBleStreamSupportsCommandsEventsAndGapResubscribe() {
        Pm1MemoryRig().use { rig ->
            val console = SessionConsole()
            rig.client.setConsole(console)

            assertEquals("OK_SAKURA_V2", rig.client.ping())
            val events = LinkedBlockingQueue<ControllerEvent>()
            assertTrue(rig.client.startEventSession(events::offer))

            rig.client.beginBindCapture(7)
            rig.controller.emitBind(token = 7, usage = 4, label = "A", fragments = listOf(1, 2, 5))
            val captured = events.poll(1, TimeUnit.SECONDS) as? BindCaptureEvent
            assertNotNull(captured)
            assertEquals(7, captured.token)
            assertEquals(4, captured.usage)
            assertEquals("A", captured.label)
            assertTrue(rig.controller.awaitCommand("QX 3 9"))

            rig.client.selectContext(ControllerContext.APEX)
            val context = events.poll(1, TimeUnit.SECONDS) as? MetadataEvent
            assertNotNull(context)
            assertEquals(ControllerContext.APEX, context.context)

            assertEquals(
                mapOf("sensitivity" to "1.0", "macro_enabled" to "0"),
                rig.client.hotParams(),
            )

            rig.controller.emitParameter("sensitivity", "1.25", skipSequence = true)
            assertTrue(events.poll(1, TimeUnit.SECONDS) is ParameterEvent)
            assertEquals(3 to 12, rig.client.resubscribeEvents())
            assertEquals(2, rig.controller.subscribeCount)

            assertTrue(
                console.snapshot().any { entry ->
                    entry.kind == SessionConsoleKind.INFO &&
                        entry.text.matches(Regex("P completed in \\d+ ms"))
                },
                "request completion timing must be recorded without response payloads",
            )
        }
    }

    @Test
    fun repositoryRefreshesFromChipAndConvergesAfterInterleavedPcAndBleUpdates() {
        Pm1MemoryRig().use { rig ->
            val snapshots = LinkedBlockingQueue<DeviceSnapshot>()
            val repository = DeviceRepository(SessionConsole(), snapshots::offer)
            try {
                repository.attach(rig.client)
                val initial = snapshots.awaitSnapshot { it.connected && !it.synchronizing }
                assertEquals("Synchronized with ESP32", initial.status)
                assertEquals("1.0", initial.params["sensitivity"])
                assertEquals("AK-47", initial.runtime?.activeProfile)
                assertEquals(42, initial.host?.eventCount)
                assertEquals(1_000, initial.capabilities?.totalBytes)

                repository.setParameter("sensitivity", "1.10")
                assertEquals("1.10", snapshots.awaitSnapshot { it.params["sensitivity"] == "1.10" }.params["sensitivity"])

                rig.controller.applyPcUpdate("sensitivity", "1.20")
                assertEquals("1.20", snapshots.awaitSnapshot { it.params["sensitivity"] == "1.20" }.params["sensitivity"])

                repository.setParameter("sensitivity", "1.30")
                val final = snapshots.awaitSnapshot { it.params["sensitivity"] == "1.30" }
                assertEquals("1.30", final.params["sensitivity"])

                rig.controller.emitParameter("macro_enabled", "1", skipSequence = true)
                assertTrue(rig.controller.awaitSubscribeCount(2))
            } finally {
                repository.close()
            }
        }
    }

    @Test
    fun usbAndBleShareControllerConfirmedGamepadMappingWithoutOptimisticState() {
        listOf("USB / CH343", "BLE / bonded owner").forEach { label ->
            Pm1MemoryRig(autoMappingEvents = false, transportLabel = label).use { rig ->
                val snapshots = LinkedBlockingQueue<DeviceSnapshot>()
                val repository = DeviceRepository(SessionConsole(), snapshots::offer)
                try {
                    repository.attach(rig.client)
                    val initial = snapshots.awaitSnapshot {
                        it.connected && !it.synchronizing && it.gamepadMapping != null
                    }
                    assertEquals(label, initial.transportLabel)
                    assertEquals(7, initial.gamepadMapping?.revision)

                    val results = LinkedBlockingQueue<Result<Long>>()
                    repository.mutateGamepadMapping(
                        GamepadMutation.add(
                            7,
                            GamepadTargetId(2),
                            GamepadSourceId(0x0104),
                        ),
                        results::offer,
                    )
                    assertTrue(rig.controller.awaitCommand("ZK 7 0 2 260"))
                    val beforeEvent = snapshots.awaitSnapshot {
                        it.status == "Waiting for controller mapping confirmation"
                    }
                    assertEquals(7, beforeEvent.gamepadMapping?.revision)
                    assertNull(results.poll(100, TimeUnit.MILLISECONDS))

                    val busy = LinkedBlockingQueue<Result<Long>>()
                    repository.mutateGamepadMapping(
                        GamepadMutation.clearTarget(7, GamepadTargetId(1)),
                        busy::offer,
                    )
                    assertTrue(busy.poll(1, TimeUnit.SECONDS)?.isFailure == true)
                    assertEquals(7, beforeEvent.gamepadMapping?.revision)

                    rig.controller.emitGamepadMapping()
                    val confirmed = snapshots.awaitSnapshot { it.gamepadMapping?.revision == 8L }
                    assertEquals(
                        GamepadMappingEntry(GamepadTargetId(2), GamepadSourceId(0x0104)),
                        confirmed.gamepadMapping?.entries?.last(),
                    )
                    assertEquals(8, results.poll(1, TimeUnit.SECONDS)?.getOrThrow())

                    val stale = LinkedBlockingQueue<Result<Long>>()
                    repository.mutateGamepadMapping(
                        GamepadMutation.clearTarget(7, GamepadTargetId(1)),
                        stale::offer,
                    )
                    assertTrue(stale.poll(1, TimeUnit.SECONDS)?.isFailure == true)
                    assertEquals(8, confirmed.gamepadMapping?.revision)

                    val captures = LinkedBlockingQueue<Result<GamepadCaptureEvent>>()
                    repository.beginGamepadCapture(GamepadTargetId(6), captures::offer)
                    assertTrue(rig.controller.awaitCommand("ZD 1 6"))
                    rig.controller.emitGamepadCapture(1, 0x0004, 6)
                    assertEquals(GamepadSourceId(0x0004), captures.poll(1, TimeUnit.SECONDS)?.getOrThrow()?.source)

                    rig.controller.applyPcMappingUpdate(skipSequence = true)
                    assertTrue(rig.controller.awaitSubscribeCount(2))
                    assertEquals(9, snapshots.awaitSnapshot { it.gamepadMapping?.revision == 9L }
                        .gamepadMapping?.revision)
                } finally {
                    repository.close()
                }
            }
        }
    }

    @Test
    fun repositoryPreservesCompleteControllerOwnedApexParameters() {
        val apexParams = linkedMapOf(
            "c1.f06" to "1", "c1.f07" to "0", "c1.f08" to "1",
            "c1.f09" to "1", "c1.f10" to "1", "c1.f11" to "1",
            "c1.f12" to "Mouse 4", "c1.f13" to "Mouse 5",
            "c1.f14" to "Caps Lock", "c1.f15" to "Scroll Lock",
            "c1.f16" to "Left Shift", "c1.f17" to "E",
            "c1.f18" to "Space", "c1.f19" to "W",
            "c1.f20" to "Wheel Up", "c1.f21" to "20",
            "c1.f22" to "1920x1080",
        )
        Pm1MemoryRig(initialParams = apexParams).use { rig ->
            val snapshots = LinkedBlockingQueue<DeviceSnapshot>()
            val repository = DeviceRepository(SessionConsole(), snapshots::offer)
            try {
                repository.attach(rig.client)
                val synchronized = snapshots.awaitSnapshot { it.connected && !it.synchronizing }
                assertEquals(17, synchronized.params.size)
                assertEquals("Mouse 4", synchronized.params["c1.f12"])
                assertEquals("Caps Lock", synchronized.params["c1.f14"])
                assertEquals("Wheel Up", synchronized.params["c1.f20"])
                assertEquals("1920x1080", synchronized.params["c1.f22"])
            } finally {
                repository.close()
            }
        }
    }

    @Test
    fun repositoryWaitsForConfirmationAndSuppressesIntermediateContextUi() {
        Pm1MemoryRig(autoContextEvents = false).use { rig ->
            val snapshots = LinkedBlockingQueue<DeviceSnapshot>()
            val repository = DeviceRepository(SessionConsole(), snapshots::offer)
            try {
                repository.attach(rig.client)
                snapshots.awaitSnapshot { it.connected && !it.synchronizing }

                repository.selectContext(ControllerContext.APEX)
                assertTrue(rig.controller.awaitCommand("RT 1"))
                repository.selectContext(ControllerContext.RUST)
                assertFalse(
                    rig.controller.awaitCommand("RT 0", timeoutMs = 150),
                    "the final request must wait until the in-flight selection is confirmed",
                )

                rig.controller.emitMetadata(ControllerContext.APEX)
                assertTrue(rig.controller.awaitCommand("RT 0"))
                val intermediate = mutableListOf<DeviceSnapshot>()
                snapshots.drainTo(intermediate)
                assertTrue(
                    intermediate.none { it.activeContext == ControllerContext.APEX },
                    "an intermediate controller context must not repaint the final requested UI",
                )

                rig.controller.emitMetadata(ControllerContext.RUST)
                val confirmed = snapshots.awaitSnapshot {
                    it.activeContext == ControllerContext.RUST && it.status == "Synchronized with ESP32"
                }
                assertEquals(ControllerContext.RUST, confirmed.activeContext)

                repository.selectInputMode(ControllerInputMode.JOYSTICK)
                assertTrue(rig.controller.awaitCommand("RV JOYSTICK"))
                repository.selectInputMode(ControllerInputMode.MOUSE)
                assertFalse(rig.controller.awaitCommand("RV MOUSE", timeoutMs = 150))

                rig.controller.emitMetadata(
                    ControllerContext.RUST,
                    ControllerInputMode.JOYSTICK,
                )
                assertTrue(rig.controller.awaitCommand("RV MOUSE"))
                rig.controller.emitMetadata(
                    ControllerContext.RUST,
                    ControllerInputMode.MOUSE,
                )
                val inputConfirmed = snapshots.awaitSnapshot {
                    it.inputMode == ControllerInputMode.MOUSE && it.status == "Synchronized with ESP32"
                }
                assertEquals(ControllerInputMode.MOUSE, inputConfirmed.inputMode)
            } finally {
                repository.close()
            }
        }
    }

    @Test
    fun repositoryLoadsAndDecodesTheControllerArchiveDuringSynchronization() {
        val archiveBytes = """
            {"format_version":3,"created_at_utc":"2026-08-10T12:00:00Z","context":"Primary",
             "control_state":{"selected_weapon":"AK-47"},"apex_settings":null,
             "macro_vault":{"index_pvault":null,"pack_files":[]},"presets":{},"gamepad_mapping_b64":"AQIDBA=="}
        """.trimIndent().toByteArray(StandardCharsets.UTF_8)
        Pm1MemoryRig(archiveBytes = archiveBytes).use { rig ->
            val snapshots = LinkedBlockingQueue<DeviceSnapshot>()
            val repository = DeviceRepository(SessionConsole(), snapshots::offer)
            try {
                repository.attach(rig.client)
                val synchronized = snapshots.awaitSnapshot { it.connected && !it.synchronizing }
                assertEquals(
                    "AK-47",
                    synchronized.archive?.controlState?.get("selected_weapon"),
                )
                assertEquals(
                    ControllerArchiveCodec.decode(archiveBytes).context,
                    synchronized.archive?.context,
                )
            } finally {
                repository.close()
            }
        }
    }

    @Test
    fun repositoryPersistsAppliesAndDeletesControllerOwnedPresets() {
        val archiveBytes = """
            {"format_version":3,"created_at_utc":"2026-08-10T12:00:00Z","context":"Primary",
             "control_state":{"selected_weapon":"AK-47"},"apex_settings":null,
             "macro_vault":{"index_pvault":null,"pack_files":[]},"presets":{},"gamepad_mapping_b64":"AQIDBA=="}
        """.trimIndent().toByteArray(StandardCharsets.UTF_8)
        Pm1MemoryRig(archiveBytes = archiveBytes).use { rig ->
            val snapshots = LinkedBlockingQueue<DeviceSnapshot>()
            val results = LinkedBlockingQueue<String>()
            val repository = DeviceRepository(SessionConsole(), snapshots::offer)
            try {
                repository.attach(rig.client)
                snapshots.awaitSnapshot { it.connected && !it.synchronizing }

                repository.saveCurrentPreset("  Desk  ", results::offer)
                assertEquals("Preset saved on ESP32", results.poll(2, TimeUnit.SECONDS))
                assertTrue(rig.controller.awaitArchive { "Desk" in it.presets })

                repository.applyPreset("Desk")
                assertTrue(rig.controller.awaitCommand("S sensitivity 1.0"))

                repository.deletePreset("Desk", results::offer)
                assertEquals("Preset deleted from ESP32", results.poll(2, TimeUnit.SECONDS))
                assertTrue(rig.controller.awaitArchive { "Desk" !in it.presets })
            } finally {
                repository.close()
            }
        }
    }

    @Test
    fun repositoryImportsExportsAndDeletesControllerOwnedMethodPacks() {
        val archiveBytes = """
            {"format_version":3,"created_at_utc":"2026-08-10T12:00:00Z","context":"Primary",
             "control_state":{"selected_weapon":"AK-47"},"apex_settings":null,
             "macro_vault":{"index_pvault":null,"pack_files":[]},"presets":{},"gamepad_mapping_b64":"AQIDBA=="}
        """.trimIndent().toByteArray(StandardCharsets.UTF_8)
        val methodBytes = """
            {"macros":{"tap":{"steps":[[1,-2],[3,4]],"delay_ms":7}}}
        """.trimIndent().toByteArray(StandardCharsets.UTF_8)
        Pm1MemoryRig(archiveBytes = archiveBytes).use { rig ->
            val snapshots = LinkedBlockingQueue<DeviceSnapshot>()
            val results = LinkedBlockingQueue<String>()
            val exports = LinkedBlockingQueue<ByteArray?>()
            val repository = DeviceRepository(SessionConsole(), snapshots::offer)
            try {
                repository.attach(rig.client)
                snapshots.awaitSnapshot { it.connected && !it.synchronizing }

                repository.importMethodPacks(listOf("alpha.json" to methodBytes), results::offer)
                assertEquals("Imported 1 method into alpha on ESP32", results.poll(5, TimeUnit.SECONDS))
                assertTrue(rig.controller.awaitArchive(5_000) {
                    ControllerMethodVault.listPacks(it.macroVault) == mapOf("alpha" to listOf("tap"))
                })

                repository.exportMethodPack("alpha", exports::offer)
                val exported = requireNotNull(exports.poll(5, TimeUnit.SECONDS))
                assertTrue(String(exported, StandardCharsets.UTF_8).contains("\"tap\""))

                repository.deleteMethodPack("alpha", results::offer)
                assertEquals("Deleted alpha from ESP32", results.poll(5, TimeUnit.SECONDS))
                assertTrue(rig.controller.awaitArchive(5_000) {
                    ControllerMethodVault.listPacks(it.macroVault).isEmpty()
                })
            } finally {
                repository.close()
            }
        }
    }

    @Test
    fun profileActivationCarriesAllModulesAndDuplicateBindNeverReachesController() {
        Pm1MemoryRig().use { rig ->
            val snapshots = LinkedBlockingQueue<DeviceSnapshot>()
            val repository = DeviceRepository(SessionConsole(), snapshots::offer)
            try {
                repository.attach(rig.client)
                snapshots.awaitSnapshot { it.connected && !it.synchronizing }

                repository.setParameter("w_AK-47_bind", "Mouse 4")
                assertTrue(rig.controller.awaitCommand("S w_AK-47_bind Mouse 4"))
                snapshots.awaitSnapshot { it.params["w_AK-47_bind"] == "Mouse 4" }
                repository.setParameter("w_LR-300_bind", "  Mouse 4 ")
                snapshots.awaitSnapshot { it.lastError?.contains("already assigned") == true }
                assertFalse(rig.controller.hasCommand("S w_LR-300_bind Mouse 4"))

                repository.setProfileParameter("AK-47", "gas", "1")
                snapshots.awaitSnapshot { it.params["w_AK-47_gas"] == "1" }
                repository.selectProfile("AK-47")
                assertTrue(rig.controller.awaitCommand("S active_weapon AK-47"))
                for ((key, value) in ControllerProfileEditor.activationBatch(
                    mapOf("w_AK-47_bind" to "Mouse 4", "w_AK-47_gas" to "1"),
                    "AK-47",
                ).drop(1)) {
                    assertTrue(rig.controller.awaitCommand("S $key $value"), "missing activation field $key")
                }
            } finally {
                repository.close()
            }
        }
    }

    @Test
    fun burstAndGasToggleMutuallyExcludesAndUiSnapshotConverges() {
        Pm1MemoryRig().use { rig ->
            val snapshots = LinkedBlockingQueue<DeviceSnapshot>()
            val repository = DeviceRepository(SessionConsole(), snapshots::offer)
            try {
                repository.attach(rig.client)
                snapshots.awaitSnapshot { it.connected && !it.synchronizing }

                repository.setProfileParameter("SAR", "gas", "1")
                snapshots.awaitSnapshot { it.params["w_SAR_gas"] == "1" }

                repository.toggleProfileParameter("SAR", "burst")
                assertTrue(rig.controller.awaitCommand("S w_SAR_burst 1"))
                assertTrue(rig.controller.awaitCommand("S w_SAR_gas 0"))
                val burst = snapshots.awaitSnapshot {
                    it.params["w_SAR_burst"] == "1" && it.params["w_SAR_gas"] == "0"
                }
                assertEquals("1", burst.params["w_SAR_burst"])
                assertEquals("0", burst.params["w_SAR_gas"])

                repository.toggleProfileParameter("SAR", "gas")
                assertTrue(rig.controller.awaitCommand("S w_SAR_gas 1"))
                assertTrue(rig.controller.awaitCommand("S w_SAR_burst 0"))
                val gas = snapshots.awaitSnapshot {
                    it.params["w_SAR_burst"] == "0" && it.params["w_SAR_gas"] == "1"
                }
                assertEquals("0", gas.params["w_SAR_burst"])
                assertEquals("1", gas.params["w_SAR_gas"])

                repository.setProfileParameter("SAR", "burst_delay", "10.00")
                assertTrue(rig.controller.awaitCommand("S w_SAR_burst_delay 10.00"))
                assertEquals(
                    "10.00",
                    snapshots.awaitSnapshot { it.params["w_SAR_burst_delay"] == "10.00" }
                        .params["w_SAR_burst_delay"],
                )
            } finally {
                repository.close()
            }
        }
    }

    @Test
    fun sightSelectorUpdatesRepositoryImmediatelyAfterHotParamAck() {
        Pm1MemoryRig().use { rig ->
            val snapshots = LinkedBlockingQueue<DeviceSnapshot>()
            val repository = DeviceRepository(SessionConsole(), snapshots::offer)
            try {
                repository.attach(rig.client)
                snapshots.awaitSnapshot { it.connected && !it.synchronizing }

                repository.setProfileParameter("AK-47", "sight", "Holosight")
                val updated = snapshots.awaitSnapshot {
                    it.params["w_AK-47_sight"] == "Holosight"
                }
                assertEquals("Holosight", updated.params["w_AK-47_sight"])
                assertTrue(rig.controller.awaitCommand("S w_AK-47_sight Holosight"))
            } finally {
                repository.close()
            }
        }
    }
}

private class Pm1MemoryRig(
    autoContextEvents: Boolean = true,
    autoMappingEvents: Boolean = true,
    transportLabel: String = "BLE",
    archiveBytes: ByteArray? = null,
    initialParams: Map<String, String> = linkedMapOf(
        "sensitivity" to "1.0",
        "macro_enabled" to "0",
    ),
) : Closeable {
    private val clientInbound = BleStreamBuffer()
    private val controllerInbound = BleStreamBuffer()
    private val clientDuplex = MemoryDuplex(transportLabel, clientInbound, controllerInbound)
    private val controllerDuplex = MemoryDuplex("fixture", controllerInbound, clientInbound)
    val controller = DeterministicPm1Controller(
        controllerDuplex,
        autoContextEvents,
        autoMappingEvents,
        archiveBytes,
        initialParams,
    )
    val client = Pm1Client(clientDuplex)

    init {
        controller.start()
    }

    override fun close() {
        client.close()
        controller.close()
        clientInbound.close()
        controllerInbound.close()
    }
}

private class MemoryDuplex(
    override val label: String,
    private val incoming: BleStreamBuffer,
    private val outgoing: BleStreamBuffer,
) : Pm1Duplex {
    private val closed = AtomicBoolean(false)

    override fun read(buffer: ByteArray, timeoutMs: Int): Int = incoming.read(buffer, timeoutMs)

    override fun write(bytes: ByteArray, timeoutMs: Int) {
        check(!closed.get()) { "memory duplex is closed" }
        check(outgoing.offer(bytes)) { "memory duplex overflow" }
    }

    override fun close() {
        closed.set(true)
        incoming.close()
    }
}

private class DeterministicPm1Controller(
    private val port: Pm1Duplex,
    private val autoContextEvents: Boolean,
    private val autoMappingEvents: Boolean,
    archiveBytes: ByteArray?,
    initialParams: Map<String, String>,
) : Closeable {
    private val running = AtomicBoolean(false)
    private val commands = CopyOnWriteArrayList<String>()
    private val pending = ByteArrayOutputStream()
    private val sendGuard = Any()
    private var worker: Thread? = null
    private var sequence = 8
    private var context = ControllerContext.RUST
    private var inputMode = ControllerInputMode.MOUSE
    @Volatile private var archiveBytes: ByteArray? = archiveBytes
    private var uploadExpectedLength = 0
    private var uploadExpectedCrc = 0L
    private var archiveUpload = ByteArrayOutputStream()
    private val params = LinkedHashMap(initialParams)
    private var gamepadRevision = 7L
    private val gamepadEntries = mutableListOf(
        GamepadMappingEntry(GamepadTargetId(1), GamepadSourceId(0x0004)),
    )

    @Volatile var subscribeCount: Int = 0
        private set

    fun start() {
        if (!running.compareAndSet(false, true)) return
        worker = Thread({ loop() }, "pm1-memory-controller").apply {
            isDaemon = true
            start()
        }
    }

    fun emitBind(token: Long, usage: Int, label: String, fragments: List<Int>) {
        sequence += 1
        send(
            "PM1 EVENT boot=3 seq=$sequence type=ZG a=$token b=$usage c=2 d=${label.b64()}\n",
            fragments,
        )
    }

    fun emitGamepadCapture(token: Long, source: Int, target: Int) {
        sequence += 1
        send("PM1 EVENT boot=3 seq=$sequence type=ZG a=$token b=$source c=$target d=\n")
    }

    fun emitGamepadMapping(skipSequence: Boolean = false) {
        sequence += if (skipSequence) 2 else 1
        val payload = gamepadPayload()
        val crc = CRC32().apply { update(payload) }.value
        send(
            "PM1 EVENT boot=3 seq=$sequence type=ZL a=$gamepadRevision b=$crc " +
                "d=${Base64.getEncoder().encodeToString(payload)}\n",
        )
    }

    fun applyPcMappingUpdate(skipSequence: Boolean = false) {
        gamepadEntries += GamepadMappingEntry(GamepadTargetId(3), GamepadSourceId(0x0005))
        gamepadRevision += 1
        emitGamepadMapping(skipSequence)
    }

    fun emitParameter(key: String, value: String, skipSequence: Boolean = false) {
        sequence += if (skipSequence) 2 else 1
        params[key] = value
        send(
            "PM1 EVENT boot=3 seq=$sequence type=param key_b64=${key.b64()} " +
                "value_b64=${value.b64()} ctx=${context.wireId}\n",
            listOf(2, 1, 7),
        )
    }

    fun applyPcUpdate(key: String, value: String) = emitParameter(key, value)

    fun emitMetadata(
        selectedContext: ControllerContext,
        selectedInputMode: ControllerInputMode = inputMode,
    ) {
        context = selectedContext
        inputMode = selectedInputMode
        sequence += 1
        send(
            "PM1 EVENT boot=3 seq=$sequence type=metadata changed=context " +
                "ctx=${context.wireId} input=${inputMode.wireValue}\n",
        )
    }

    fun awaitCommand(command: String, timeoutMs: Long = 1_000): Boolean =
        waitUntil(timeoutMs) { commands.contains(command) }

    fun awaitSubscribeCount(expected: Int, timeoutMs: Long = 1_000): Boolean =
        waitUntil(timeoutMs) { subscribeCount >= expected }

    fun hasCommand(expected: String): Boolean = expected in commands

    fun awaitArchive(
        timeoutMs: Long = 2_000,
        predicate: (com.periphmanager.android.state.ControllerArchive) -> Boolean,
    ): Boolean = waitUntil(timeoutMs) {
        archiveBytes?.let { bytes -> runCatching { ControllerArchiveCodec.decode(bytes) }.getOrNull() }
            ?.let(predicate) == true
    }

    override fun close() {
        running.set(false)
        port.close()
        worker?.interrupt()
        worker = null
    }

    private fun loop() {
        val read = ByteArray(128)
        try {
            while (running.get()) {
                val count = port.read(read, 50)
                if (count <= 0) continue
                pending.write(read, 0, count)
                consumeLines()
            }
        } catch (_: Exception) {
            if (running.get()) throw AssertionError("in-memory controller stopped unexpectedly")
        }
    }

    private fun consumeLines() {
        while (true) {
            val bytes = pending.toByteArray()
            val newline = bytes.indexOf('\n'.code.toByte())
            if (newline < 0) return
            val command = String(bytes, 0, newline, StandardCharsets.UTF_8).trimEnd('\r')
            pending.reset()
            pending.write(bytes, newline + 1, bytes.size - newline - 1)
            if (command.isNotEmpty()) handle(command)
        }
    }

    private fun handle(command: String) {
        commands += command
        when {
            command == "P" -> send("OK_SAKURA_V2\n")
            command.startsWith("ZD ") -> send("PM1 $command\n")
            command == "ZF" -> send("PM1 ZF\n")
            command == "QS" -> {
                subscribeCount += 1
                send("PM1 EVENTS READY boot=3 seq=$sequence\n")
            }
            command.startsWith("QX ") -> Unit
            command.startsWith("RT ") -> {
                context = if (command.endsWith(" 1")) ControllerContext.APEX else ControllerContext.RUST
                send("PM1 PARAM_OK ctx ${context.wireId}\n")
                if (autoContextEvents) emitMetadata(context)
            }
            command.startsWith("RV ") -> {
                inputMode = if (command.endsWith(" JOYSTICK")) {
                    ControllerInputMode.JOYSTICK
                } else {
                    ControllerInputMode.MOUSE
                }
                send("PM1 PARAM_OK input_mode ${inputMode.wireValue}\n")
                if (autoContextEvents) emitMetadata(context, inputMode)
            }
            command == "L" -> {
                send("PM1 PARAMS ${params.size}\n")
                params.forEach { (key, value) -> send("$key $value\n") }
                send("PM1 PARAMS END\n")
            }
            command == "T" -> send(
                "PM1 RUNTIME enabled=0 streaming=0 active=AK-47 crouch=0 k_crouch=0 " +
                    "k_ads=0 game=${context.name} input=${inputMode.wireValue}\n",
            )
            command == "H" -> send("USBH STATUS ready=1 active=1 addr=2 iface=0 buttons=8 events=42\n")
            command == "Q" -> send("PM1 CAPS 1000 500 128 9\n")
            command == "F" -> send("PM1 FW_EMPTY\n")
            command == "G" -> sendArchive()
            command == "ZJ" -> sendGamepadSnapshot()
            command.startsWith("ZK ") -> mutateGamepadMapping(command)
            command.startsWith("W ") -> beginArchiveUpload(command)
            command.startsWith("D ") -> appendArchiveUpload(command)
            command == "E" -> finishArchiveUpload()
            command.startsWith("S ") -> {
                val parts = command.split(' ', limit = 3)
                val key = parts[1]
                val value = parts[2]
                params[key] = value
                send("PM1 PARAM_OK $key\n")
                emitParameter(key, value)
            }
            else -> send("PM1 ERROR unsupported\n")
        }
    }

    private fun send(line: String, fragments: List<Int> = listOf(Int.MAX_VALUE)) {
        val bytes = line.toByteArray(StandardCharsets.UTF_8)
        synchronized(sendGuard) {
            var offset = 0
            var index = 0
            while (offset < bytes.size) {
                val requested = fragments[index % fragments.size].coerceAtLeast(1)
                val end = minOf(bytes.size, offset + requested)
                port.write(bytes.copyOfRange(offset, end), 100)
                offset = end
                index += 1
            }
        }
    }

    private fun sendArchive() {
        val bytes = archiveBytes ?: return send("PM1 EMPTY\n")
        val crc = CRC32().apply { update(bytes) }.value
        send("PM1 DATA ${bytes.size} $crc\n")
        bytes.asList().chunked(96).forEach { chunk ->
            val raw = chunk.toByteArray()
            send("D ${Base64.getEncoder().encodeToString(raw)}\n", listOf(3, 7, 1))
        }
        send("PM1 END\n")
    }

    private fun sendGamepadSnapshot() {
        val payload = gamepadPayload()
        val crc = CRC32().apply { update(payload) }.value
        send("PM1 ZJ $gamepadRevision $crc ${Base64.getEncoder().encodeToString(payload)}\n")
    }

    private fun mutateGamepadMapping(command: String) {
        val parts = command.split(' ')
        val expected = parts.getOrNull(1)?.toLongOrNull()
        val operation = parts.getOrNull(2)?.toIntOrNull()
        val target = parts.getOrNull(3)?.toIntOrNull()
        val source = parts.getOrNull(4)?.toIntOrNull()
        if (expected != gamepadRevision || operation == null || target == null || source == null) {
            send("PM1 ERROR stale mapping\n")
            return
        }
        when (operation) {
            0 -> gamepadEntries += GamepadMappingEntry(GamepadTargetId(target), GamepadSourceId(source))
            1 -> gamepadEntries.remove(
                GamepadMappingEntry(GamepadTargetId(target), GamepadSourceId(source)),
            )
            2 -> gamepadEntries.removeAll { it.target.value == target }
            3 -> {
                gamepadEntries.clear()
                gamepadEntries += GamepadMappingEntry(GamepadTargetId(1), GamepadSourceId(0x0004))
            }
        }
        gamepadRevision += 1
        send("PM1 ZK $gamepadRevision\n")
        if (autoMappingEvents) emitGamepadMapping()
    }

    private fun gamepadPayload(): ByteArray {
        val out = ByteArrayOutputStream(24 + gamepadEntries.size * 3)
        out.write(2)
        repeat(4) { shift -> out.write(((gamepadRevision shr (shift * 8)) and 0xff).toInt()) }
        out.write(gamepadEntries.size)
        gamepadEntries.forEach { entry ->
            out.write(entry.target.value)
            out.write(entry.source.value and 0xff)
            out.write((entry.source.value shr 8) and 0xff)
        }
        listOf(256, 2048, 256, 32767).forEach { value ->
            out.write(value and 0xff)
            out.write((value shr 8) and 0xff)
        }
        out.write(0)
        out.write(0)
        listOf(1, 2, 0, 0, 0, 0, 0, 0).forEach(out::write)
        return out.toByteArray()
    }

    private fun beginArchiveUpload(command: String) {
        val parts = command.split(' ')
        uploadExpectedLength = parts.getOrNull(1)?.toIntOrNull() ?: 0
        uploadExpectedCrc = parts.getOrNull(2)?.toLongOrNull() ?: -1L
        archiveUpload = ByteArrayOutputStream(uploadExpectedLength)
        send("PM1 READY $uploadExpectedLength $uploadExpectedCrc\n")
    }

    private fun appendArchiveUpload(command: String) {
        archiveUpload.write(Base64.getDecoder().decode(command.removePrefix("D ")))
        send("PM1 NEXT ${archiveUpload.size()}\n")
    }

    private fun finishArchiveUpload() {
        val bytes = archiveUpload.toByteArray()
        val crc = CRC32().apply { update(bytes) }.value
        if (bytes.size == uploadExpectedLength && crc == uploadExpectedCrc) archiveBytes = bytes
        send("PM1 SAVED ${bytes.size} $crc\n")
    }

    private fun String.b64(): String = Base64.getEncoder().encodeToString(toByteArray(StandardCharsets.UTF_8))

    private fun waitUntil(timeoutMs: Long, condition: () -> Boolean): Boolean {
        val deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(timeoutMs)
        while (System.nanoTime() < deadline) {
            if (condition()) return true
            Thread.sleep(5)
        }
        return condition()
    }
}

private fun LinkedBlockingQueue<DeviceSnapshot>.awaitSnapshot(
    timeoutMs: Long = 2_000,
    predicate: (DeviceSnapshot) -> Boolean,
): DeviceSnapshot {
    val deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(timeoutMs)
    while (System.nanoTime() < deadline) {
        val remaining = deadline - System.nanoTime()
        val next = poll(remaining.coerceAtLeast(1), TimeUnit.NANOSECONDS)
            ?: break
        if (predicate(next)) return next
    }
    throw AssertionError("matching controller snapshot was not published")
}
