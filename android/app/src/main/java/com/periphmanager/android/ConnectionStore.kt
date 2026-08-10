package com.periphmanager.android

import android.content.Context
import com.periphmanager.android.transport.NetworkAccessInfo

enum class ConnectionMode { USB, WIFI }

class ConnectionStore(context: Context) {
    private val prefs = context.getSharedPreferences("controller_connection", Context.MODE_PRIVATE)

    fun mode(): ConnectionMode = runCatching {
        ConnectionMode.valueOf(prefs.getString("mode", ConnectionMode.USB.name).orEmpty())
    }.getOrDefault(ConnectionMode.USB)

    fun setMode(mode: ConnectionMode) {
        prefs.edit().putString("mode", mode.name).apply()
    }

    fun save(info: NetworkAccessInfo) {
        prefs.edit()
            .putString("ssid", info.ssid)
            .putString("password", info.password)
            .putString("host", info.host)
            .putInt("port", info.port)
            .apply()
    }

    fun load(): NetworkAccessInfo? {
        val ssid = prefs.getString("ssid", null) ?: return null
        val password = prefs.getString("password", null) ?: return null
        val host = prefs.getString("host", "192.168.4.1") ?: "192.168.4.1"
        val port = prefs.getInt("port", 46231)
        return NetworkAccessInfo(ssid, password, host, port)
    }

    fun endpoint(): NetworkAccessInfo = load()
        ?: NetworkAccessInfo("", "", "192.168.4.1", 46231)
}
