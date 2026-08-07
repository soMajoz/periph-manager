package com.periphmanager.android.transport

import kotlin.test.Test
import kotlin.test.assertEquals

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
}
