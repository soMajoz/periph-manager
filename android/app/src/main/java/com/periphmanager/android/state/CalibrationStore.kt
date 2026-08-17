package com.periphmanager.android.state

import android.content.Context
import org.json.JSONObject
import java.util.Locale

/**
 * Android-only recoil calibration memory.
 *
 * The key includes the active profile and the selected sight/muzzle pair, so
 * a correction learned for AK47 + 8x never changes AK47 + holographic.  The
 * controller receives only the currently active value through `w_*_calib`;
 * this store remains the source of truth for the complete calibration set and
 * can be exported when a final firmware bake-in is requested.
 */
class CalibrationStore(context: Context) {
    private val preferences = context.getSharedPreferences(PREFERENCES, Context.MODE_PRIVATE)

    fun multiplier(profileId: String, sight: String, muzzle: String): Float =
        preferences.getFloat(key(profileId, sight, muzzle), 1.0f).coerceIn(MIN, MAX)

    fun set(profileId: String, sight: String, muzzle: String, value: Float): Float {
        val normalized = value.coerceIn(MIN, MAX)
        preferences.edit().putFloat(key(profileId, sight, muzzle), normalized).apply()
        return normalized
    }

    fun adjust(profileId: String, sight: String, muzzle: String, delta: Float): Float =
        set(profileId, sight, muzzle, multiplier(profileId, sight, muzzle) + delta)

    fun reset(profileId: String, sight: String, muzzle: String): Float =
        set(profileId, sight, muzzle, 1.0f)

    /** Stable JSON export for later conversion into firmware constants. */
    fun exportJson(): String {
        val output = JSONObject()
        output.put("version", 1)
        output.put("range", JSONObject().put("min", MIN).put("max", MAX).put("step", STEP))
        val entries = JSONObject()
        preferences.all.keys
            .filter { it.startsWith(KEY_PREFIX) }
            .sorted()
            .forEach { storedKey ->
                val value = preferences.getFloat(storedKey, 1.0f).coerceIn(MIN, MAX)
                entries.put(storedKey.removePrefix(KEY_PREFIX), String.format(Locale.US, "%.4f", value).toFloat())
            }
        output.put("entries", entries)
        return output.toString(2)
    }

    private fun key(profileId: String, sight: String, muzzle: String): String =
        KEY_PREFIX + listOf(profileId, sight, muzzle).joinToString("|") { it.trim() }

    private companion object {
        const val PREFERENCES = "rust_recoil_calibration"
        const val KEY_PREFIX = "calib|"
        const val MIN = 0.25f
        const val MAX = 2.5f
        const val STEP = 0.05f
    }
}
