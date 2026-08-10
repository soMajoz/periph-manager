package com.periphmanager.android

import android.content.Context

enum class BleConnectionMode { USB, BLE }

/** Stores only connection preference and a selected Android bond hint. */
class BleConnectionStore(context: Context) {
    private val prefs = context.getSharedPreferences("controller_connection", Context.MODE_PRIVATE)

    fun mode(): BleConnectionMode = runCatching {
        BleConnectionMode.valueOf(prefs.getString(KEY_MODE, BleConnectionMode.USB.name).orEmpty())
    }.getOrDefault(BleConnectionMode.USB)

    fun setMode(mode: BleConnectionMode) {
        prefs.edit().putString(KEY_MODE, mode.name).apply()
    }

    fun ownerAddress(): String? = prefs.getString(KEY_OWNER_ADDRESS, null)
        ?.trim()
        ?.takeIf { it.isNotEmpty() }

    fun setOwnerAddress(address: String) {
        prefs.edit().putString(KEY_OWNER_ADDRESS, address).apply()
    }

    fun clearOwnerAddress() {
        prefs.edit().remove(KEY_OWNER_ADDRESS).apply()
    }

    private companion object {
        const val KEY_MODE = "mode"
        const val KEY_OWNER_ADDRESS = "ble_owner_address"
    }
}
