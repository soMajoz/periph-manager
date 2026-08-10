package com.periphmanager.android.transport

import kotlin.test.Test
import kotlin.test.assertEquals

class BleConnectionStateTest {
    @Test
    fun foregroundBondedOwnerConnectsAndBackgroundStops() {
        val state = BleConnectionState()

        assertEquals(
            BleAction.StartScan(pairing = false),
            state.onForeground(hasPermission = true, bondedOwnerAddress = OWNER),
        )
        assertEquals(
            BleAction.Connect(OWNER),
            state.onScanMatch(address = OWNER, isBonded = true, serviceMatches = true),
        )
        assertEquals(BleAction.Disconnect, state.onBackground())
    }

    @Test
    fun foreignDeviceNeverBecomesTheNormalOwnerSession() {
        val state = BleConnectionState()
        state.onForeground(hasPermission = true, bondedOwnerAddress = OWNER)

        assertEquals(
            BleAction.Ignore,
            state.onScanMatch(address = FOREIGN, isBonded = false, serviceMatches = true),
        )
        assertEquals(
            BleAction.Ignore,
            state.onScanMatch(address = FOREIGN, isBonded = true, serviceMatches = true),
        )
        assertEquals(
            BleAction.Ignore,
            state.onScanMatch(address = OWNER, isBonded = true, serviceMatches = false),
        )
    }

    @Test
    fun deniedPermissionDoesNotScanOrScheduleReconnect() {
        val state = BleConnectionState()

        assertEquals(
            BleAction.RequestPermissions,
            state.onForeground(hasPermission = false, bondedOwnerAddress = OWNER),
        )
        assertEquals(BleAction.Ignore, state.onPermissionResult(granted = false))
        assertEquals(BleAction.Ignore, state.onDisconnected())
    }

    @Test
    fun explicitPairingBondsAServiceMatchBeforeConnecting() {
        val state = BleConnectionState()

        assertEquals(
            BleAction.Ignore,
            state.onForeground(hasPermission = true, bondedOwnerAddress = null),
        )
        assertEquals(
            BleAction.StartScan(pairing = true),
            state.onPairRequested(hasPermission = true),
        )
        assertEquals(
            BleAction.CreateBond(FOREIGN),
            state.onScanMatch(address = FOREIGN, isBonded = false, serviceMatches = true),
        )
        assertEquals(BleAction.Connect(FOREIGN), state.onBonded(FOREIGN))
        assertEquals(FOREIGN, state.ownerAddress)
    }

    @Test
    fun reconnectBackoffIsCappedAtFiveSecondsWhileForeground() {
        val state = BleConnectionState()
        state.onForeground(hasPermission = true, bondedOwnerAddress = OWNER)
        state.onScanMatch(address = OWNER, isBonded = true, serviceMatches = true)

        listOf(500L, 1_000L, 2_000L, 4_000L, 5_000L, 5_000L).forEach { delay ->
            assertEquals(BleAction.RetryAfter(delay), state.onDisconnected())
            assertEquals(BleAction.StartScan(pairing = false), state.onRetryTimer())
            assertEquals(
                BleAction.Connect(OWNER),
                state.onScanMatch(address = OWNER, isBonded = true, serviceMatches = true),
            )
        }

        state.onSessionReady()
        assertEquals(BleAction.RetryAfter(500L), state.onDisconnected())
    }

    @Test
    fun backgroundCancelsPendingRetry() {
        val state = BleConnectionState()
        state.onForeground(hasPermission = true, bondedOwnerAddress = OWNER)
        state.onScanMatch(address = OWNER, isBonded = true, serviceMatches = true)
        assertEquals(BleAction.RetryAfter(500L), state.onDisconnected())

        assertEquals(BleAction.Disconnect, state.onBackground())
        assertEquals(BleAction.Ignore, state.onRetryTimer())
        assertEquals(BleAction.Ignore, state.onDisconnected())
    }

    private companion object {
        const val OWNER = "AA:BB:CC:DD:EE:01"
        const val FOREIGN = "AA:BB:CC:DD:EE:02"
    }
}
