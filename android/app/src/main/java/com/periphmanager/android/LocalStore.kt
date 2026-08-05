package com.periphmanager.android

import android.content.Context
import org.json.JSONObject

/** Small local preset cache; it never replaces ESP32 state. */
class LocalStore(context: Context) {
    private val prefs = context.getSharedPreferences("mobile_helpers", Context.MODE_PRIVATE)

    fun savePreset(name: String, values: Map<String, String>) {
        prefs.edit().putString("preset:$name", JSONObject(values).toString())
            .putString("latest_preset", name).apply()
    }

    fun latestPreset(): Map<String, String>? {
        val name = prefs.getString("latest_preset", null) ?: return null
        val raw = prefs.getString("preset:$name", null) ?: return null
        return runCatching {
            val objectValue = JSONObject(raw)
            buildMap {
                objectValue.keys().forEach { key -> put(key, objectValue.optString(key)) }
            }
        }.getOrNull()
    }

    fun latestPresetName(): String? = prefs.getString("latest_preset", null)

}
