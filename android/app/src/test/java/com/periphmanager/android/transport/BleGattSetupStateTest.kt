package com.periphmanager.android.transport

import kotlin.test.Test
import kotlin.test.assertEquals

class BleGattSetupStateTest {
    @Test
    fun notificationsMustBeEnabledBeforeThePm1SessionBecomesReady() {
        val state = BleGattSetupState()

        assertEquals(BleGattSetupAction.RequestMtu(256), state.onConnected())
        assertEquals(BleGattSetupAction.DiscoverServices, state.onMtuResolved(success = true, negotiatedMtu = 256))
        assertEquals(
            BleGattSetupAction.EnableNotifications,
            state.onServicesDiscovered(service = true, rx = true, tx = true, cccd = true),
        )
        assertEquals(BleGattSetupAction.Ready, state.onNotificationDescriptorWritten(success = true))
        assertEquals(256, state.mtu)
    }

    @Test
    fun missingGattContractAndFailedCccdNeverBecomeReady() {
        val missing = BleGattSetupState()
        missing.onConnected()
        missing.onMtuResolved(success = false, negotiatedMtu = 0)
        assertEquals(
            BleGattSetupAction.Fail("PM1 BLE characteristics are incomplete"),
            missing.onServicesDiscovered(service = true, rx = true, tx = false, cccd = true),
        )

        val cccdFailure = BleGattSetupState()
        cccdFailure.onConnected()
        cccdFailure.onMtuResolved(success = true, negotiatedMtu = 100)
        cccdFailure.onServicesDiscovered(service = true, rx = true, tx = true, cccd = true)
        assertEquals(
            BleGattSetupAction.Fail("PM1 BLE notifications were rejected"),
            cccdFailure.onNotificationDescriptorWritten(success = false),
        )
    }

    @Test
    fun callbacksAfterCloseAreIgnored() {
        val state = BleGattSetupState()
        state.onConnected()

        assertEquals(BleGattSetupAction.Closed, state.onDisconnected())
        assertEquals(BleGattSetupAction.Ignore, state.onMtuResolved(success = true, negotiatedMtu = 256))
        assertEquals(
            BleGattSetupAction.Ignore,
            state.onServicesDiscovered(service = true, rx = true, tx = true, cccd = true),
        )
    }

    @Test
    fun setupTimeoutRejectsAHalfInitializedSessionButNotAReadyOne() {
        val stalled = BleGattSetupState()
        stalled.onConnected()
        assertEquals(
            BleGattSetupAction.Fail("PM1 BLE setup timed out"),
            stalled.onSetupTimeout(),
        )

        val ready = BleGattSetupState()
        ready.onConnected()
        ready.onMtuResolved(success = true, negotiatedMtu = 256)
        ready.onServicesDiscovered(service = true, rx = true, tx = true, cccd = true)
        ready.onNotificationDescriptorWritten(success = true)
        assertEquals(BleGattSetupAction.Ignore, ready.onSetupTimeout())
    }
}
