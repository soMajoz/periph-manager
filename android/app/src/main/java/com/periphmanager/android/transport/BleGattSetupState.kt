package com.periphmanager.android.transport

sealed interface BleGattSetupAction {
    data class RequestMtu(val mtu: Int) : BleGattSetupAction
    data object DiscoverServices : BleGattSetupAction
    data object EnableNotifications : BleGattSetupAction
    data object Ready : BleGattSetupAction
    data class Fail(val message: String) : BleGattSetupAction
    data object Closed : BleGattSetupAction
    data object Ignore : BleGattSetupAction
}

/** Enforces the GATT ordering required before PM1 may consume the stream. */
class BleGattSetupState {
    var mtu: Int = MINIMUM_MTU
        private set

    private var phase = Phase.NEW

    fun onConnected(): BleGattSetupAction {
        if (phase != Phase.NEW) return BleGattSetupAction.Ignore
        phase = Phase.MTU
        return BleGattSetupAction.RequestMtu(PREFERRED_MTU)
    }

    fun onMtuResolved(success: Boolean, negotiatedMtu: Int): BleGattSetupAction {
        if (phase != Phase.MTU) return BleGattSetupAction.Ignore
        mtu = if (success && negotiatedMtu in MINIMUM_MTU..MAXIMUM_MTU) negotiatedMtu else MINIMUM_MTU
        phase = Phase.SERVICES
        return BleGattSetupAction.DiscoverServices
    }

    fun onServicesDiscovered(
        service: Boolean,
        rx: Boolean,
        tx: Boolean,
        cccd: Boolean,
    ): BleGattSetupAction {
        if (phase != Phase.SERVICES) return BleGattSetupAction.Ignore
        if (!service || !rx || !tx || !cccd) {
            phase = Phase.FAILED
            return BleGattSetupAction.Fail("PM1 BLE characteristics are incomplete")
        }
        phase = Phase.NOTIFICATIONS
        return BleGattSetupAction.EnableNotifications
    }

    fun onNotificationDescriptorWritten(success: Boolean): BleGattSetupAction {
        if (phase != Phase.NOTIFICATIONS) return BleGattSetupAction.Ignore
        return if (success) {
            phase = Phase.READY
            BleGattSetupAction.Ready
        } else {
            phase = Phase.FAILED
            BleGattSetupAction.Fail("PM1 BLE notifications were rejected")
        }
    }

    fun onDisconnected(): BleGattSetupAction {
        if (phase == Phase.CLOSED) return BleGattSetupAction.Ignore
        phase = Phase.CLOSED
        return BleGattSetupAction.Closed
    }

    fun onSetupTimeout(): BleGattSetupAction {
        if (phase == Phase.READY || phase == Phase.FAILED || phase == Phase.CLOSED) {
            return BleGattSetupAction.Ignore
        }
        phase = Phase.FAILED
        return BleGattSetupAction.Fail("PM1 BLE setup timed out")
    }

    private enum class Phase { NEW, MTU, SERVICES, NOTIFICATIONS, READY, FAILED, CLOSED }

    private companion object {
        const val MINIMUM_MTU = 23
        const val PREFERRED_MTU = 256
        const val MAXIMUM_MTU = 517
    }
}
