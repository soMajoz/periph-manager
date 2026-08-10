package com.periphmanager.android.transport

import android.content.Context
import kotlin.test.Test
import kotlin.test.assertEquals

class BleReceiverRegistrationTest {
    @Test
    fun systemBluetoothBondBroadcastsAreAcceptedOnApi33AndNewer() {
        assertEquals(
            Context.RECEIVER_EXPORTED,
            BlePm1Transport.receiverFlagsForSdk(33),
        )
        assertEquals(
            Context.RECEIVER_EXPORTED,
            BlePm1Transport.receiverFlagsForSdk(35),
        )
    }
}
