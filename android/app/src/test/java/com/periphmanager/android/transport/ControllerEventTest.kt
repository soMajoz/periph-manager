package com.periphmanager.android.transport

import com.periphmanager.android.state.GamepadMappingCodec
import com.periphmanager.android.state.GamepadSourceId
import com.periphmanager.android.state.GamepadTargetId
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith

class ControllerEventTest {
    @Test
    fun parsesRuntimeAndParameterEventsWithSequenceCursor() {
        val runtime = ControllerEventParser.parse(
            "PM1 EVENT boot=12 seq=49 type=runtime mode=snapshot enabled=1 streaming=0 active_b64=Q3VzdG9tIFNNRw== crouch=0 k_crouch=1 k_ads=0",
        )
        assertEquals(RuntimeEvent(12, 49, true, true, false, "Custom SMG", false, true, false), runtime)

        val parameter = ControllerEventParser.parse(
            "PM1 EVENT boot=12 seq=50 type=param key_b64=Y3JvdWNoX2JpbmQ= value_b64=TGVmdCBDdHJs",
        )
        assertEquals(ParameterEvent(12, 50, "crouch_bind", "Left Ctrl"), parameter)
    }

    @Test
    fun sequenceTrackerReportsGapAndBootChange() {
        val tracker = EventSequenceTracker()
        assertEquals(SequenceObservation.FIRST, tracker.observe(12, 1))
        assertEquals(SequenceObservation.CONTIGUOUS, tracker.observe(12, 2))
        assertEquals(SequenceObservation.GAP, tracker.observe(12, 4))
        assertEquals(SequenceObservation.BOOT_CHANGED, tracker.observe(13, 1))
    }

    @Test
    fun subscriptionSeedRejectsBufferedFramesOlderThanReadyCursor() {
        val tracker = EventSequenceTracker()
        tracker.seed(12, 40)
        assertEquals(SequenceObservation.STALE, tracker.observe(12, 39))
        assertEquals(SequenceObservation.CONTIGUOUS, tracker.observe(12, 41))
    }

    @Test
    fun parsesHostMetadataAndUnknownEvents() {
        assertEquals(
            HostEvent(4, 9, true, true, 2, 1, 8, 41),
            ControllerEventParser.parse("PM1 EVENT boot=4 seq=9 type=host ready=1 active=1 addr=2 iface=1 buttons=8 events=41"),
        )
        assertEquals(
            MetadataEvent(4, 10, "profiles"),
            ControllerEventParser.parse("PM1 EVENT boot=4 seq=10 type=metadata changed=profiles"),
        )
        assertEquals(
            RawControllerEvent(4, 11, "error", mapOf("code" to "transport")),
            ControllerEventParser.parse("PM1 EVENT boot=4 seq=11 type=error code=transport"),
        )
    }

    @Test
    fun parsesMeasuredInternalDmaAndExternalHeapStatus() {
        val status = ControllerEventParser.parse(
            "PM1 EVENT boot=4 seq=9 type=host ready=1 active=1 addr=2 iface=1 " +
                "buttons=8 events=41 heap_int=120000 heap_int_largest=64000 " +
                "heap_dma=98000 heap_ext=8380000",
        ) as HostEvent

        assertEquals(120_000L, status.internalHeapBytes)
        assertEquals(64_000L, status.largestInternalBlockBytes)
        assertEquals(98_000L, status.dmaHeapBytes)
        assertEquals(8_380_000L, status.externalHeapBytes)
    }

    @Test
    fun rejectsNegativeAndOverflowingHeapMeasurements() {
        val prefix =
            "PM1 EVENT boot=4 seq=9 type=host ready=1 active=1 addr=2 iface=1 buttons=8 events=41 "
        assertFailsWith<IllegalArgumentException> {
            ControllerEventParser.parse(
                prefix + "heap_int=-1 heap_int_largest=1 heap_dma=1 heap_ext=1",
            )
        }
        assertFailsWith<IllegalArgumentException> {
            ControllerEventParser.parse(
                prefix + "heap_int=9223372036854775808 heap_int_largest=1 heap_dma=1 heap_ext=1",
            )
        }
    }

    @Test
    fun parsesOpaquePhysicalBindingCaptureEvent() {
        assertEquals(
            BindCaptureEvent(9, 23, 41, 57, 1, "Caps Lock"),
            ControllerEventParser.parse(
                "PM1 EVENT boot=9 seq=23 type=ZG a=41 b=57 c=1 d=Q2FwcyBMb2Nr",
            ),
        )
    }

    @Test
    fun parsesTargetAwareGamepadCaptureAndConfirmedMappingEvents() {
        assertEquals(
            GamepadCaptureEvent(9, 24, 77, GamepadSourceId(0x0104), GamepadTargetId(6)),
            ControllerEventParser.parse(
                "PM1 EVENT boot=9 seq=24 type=ZG a=77 b=260 c=6 d=",
            ),
        )

        val payload = byteArrayOf(
            2, 7, 0, 0, 0, 0,
            0, 1, 0, 8,
            0, 1, -1, 127, 0, 0,
            1, 2, 0, 0, 0, 0, 0, 0,
        )
        val encoded = java.util.Base64.getEncoder().encodeToString(payload)
        val crc = java.util.zip.CRC32().apply { update(payload) }.value
        assertEquals(
            GamepadMappingEvent(9, 25, GamepadMappingCodec.decodePayload(payload)),
            ControllerEventParser.parse(
                "PM1 EVENT boot=9 seq=25 type=ZL a=7 b=$crc d=$encoded",
            ),
        )
    }

    @Test
    fun parsesApexRuntimeWithEmptyProfileAndKeepsLiveState() {
        val event = ControllerEventParser.parse(
            "PM1 EVENT boot=8 seq=21 type=runtime mode=change ctx=1 input=mouse " +
                "enabled=1 streaming=0 active_b64= crouch=0 k_crouch=0 k_ads=0 " +
                "phase=3 jitter=1 armor_armed=1 lmb=0 rmb=1 shift=0 e=1 space=0 w=1 keys_released=0",
        )
        assertEquals(
            ApexRuntimeEvent(
                bootId = 8,
                sequence = 21,
                snapshot = false,
                inputMode = ControllerInputMode.MOUSE,
                phase = 3,
                jitterActive = true,
                armorArmed = true,
                leftButton = false,
                rightButton = true,
                shift = false,
                interact = true,
                jump = false,
                move = true,
                keysReleased = false,
            ),
            event,
        )
    }
}
