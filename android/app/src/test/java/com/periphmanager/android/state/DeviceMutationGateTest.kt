package com.periphmanager.android.state

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNull

class DeviceMutationGateTest {
    @Test
    fun controllerMutationWaitsForAuthoritativeSnapshot() {
        assertEquals("Controller is not connected", DeviceMutationGate.blockReason(connected = false, synchronizing = false))
        assertEquals("Wait for ESP32 synchronization", DeviceMutationGate.blockReason(connected = true, synchronizing = true))
        assertNull(DeviceMutationGate.blockReason(connected = true, synchronizing = false))
    }
}
