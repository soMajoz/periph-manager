package com.periphmanager.android.state

object DeviceMutationGate {
    fun blockReason(connected: Boolean, synchronizing: Boolean): String? = when {
        !connected -> "Controller is not connected"
        synchronizing -> "Wait for ESP32 synchronization"
        else -> null
    }
}
