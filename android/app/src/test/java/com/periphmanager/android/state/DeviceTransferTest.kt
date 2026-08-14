package com.periphmanager.android.state

import kotlin.test.Test
import kotlin.test.assertEquals

class DeviceTransferTest {
    @Test
    fun progressIsBoundedAndReportsTransferredBytes() {
        assertEquals(0.0f, DeviceTransfer("Uploading profiles", 0, 0).fraction)
        assertEquals(0.5f, DeviceTransfer("Uploading profiles", 50, 100).fraction)
        assertEquals(1.0f, DeviceTransfer("Uploading profiles", 150, 100).fraction)
        assertEquals("steps", DeviceTransfer("Synchronizing", 1, 7, "steps").unitLabel)
    }
}
