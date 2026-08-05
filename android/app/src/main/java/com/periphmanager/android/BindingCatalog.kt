package com.periphmanager.android

import java.util.Locale
import kotlin.math.max

/** Canonical labels understood by the ESP32 keyboard/mouse binding parser. */
object BindingCatalog {
    private val keyboard = buildList {
        addAll(('A'..'Z').map(Char::toString))
        addAll(('0'..'9').map(Char::toString))
        addAll((1..24).map { "F$it" })
        addAll(listOf(
            "Left Ctrl", "Right Ctrl", "Left Shift", "Right Shift", "Left Alt", "Right Alt",
            "Tab", "Caps Lock", "Space", "Enter", "Backspace", "Escape",
            "Up", "Down", "Left", "Right", "Insert", "Delete", "Home", "End",
            "Page Up", "Page Down", "Minus", "Equal", "Left Bracket", "Right Bracket",
            "Semicolon", "Apostrophe", "Comma", "Period", "Slash", "Backslash",
        ))
    }

    /** Full software catalogue; the controller may narrow the mouse suffix. */
    val all: List<String> = allForMouseButtonCount(32)

    fun allForMouseButtonCount(count: Int): List<String> {
        val maxButton = count.coerceIn(1, 32)
        val standardMouse = listOf("Mouse Left", "Mouse Right", "Mouse Middle").take(maxButton)
        return listOf("Unbound") + keyboard + standardMouse +
            (4..maxButton).map { "Mouse $it" }
    }

    private val aliases = mapOf(
        "left control" to "Left Ctrl", "right control" to "Right Ctrl",
        "control" to "Left Ctrl", "ctrl" to "Left Ctrl", "lctrl" to "Left Ctrl", "rctrl" to "Right Ctrl",
        "left shift" to "Left Shift", "right shift" to "Right Shift",
        "left alt" to "Left Alt", "right alt" to "Right Alt", "alt" to "Left Alt",
        "esc" to "Escape", "return" to "Enter", "spacebar" to "Space",
        "pageup" to "Page Up", "pagedown" to "Page Down", "left mouse" to "Mouse Left",
        "right mouse" to "Mouse Right", "middle mouse" to "Mouse Middle",
    )

    fun isBindingKey(key: String): Boolean =
        key.endsWith("_bind") || key == "crouch_bind" || key == "ads_bind" ||
            key == "cycle_bind" || key == "toggle_bind"

    fun normalize(raw: String): String? {
        val cleaned = clean(raw)
        if (cleaned.isEmpty()) return "Unbound"
        val exact = all.firstOrNull { clean(it) == cleaned }
        if (exact != null) return exact
        aliases[cleaned]?.let { return it }
        val best = all.minByOrNull { distance(clean(it), cleaned) } ?: return null
        val threshold = max(2, cleaned.length / 4)
        return best.takeIf { distance(clean(it), cleaned) <= threshold }
    }

    fun filter(raw: String): List<String> {
        return filter(raw, 32)
    }

    fun filter(raw: String, mouseButtonCount: Int): List<String> {
        val query = clean(raw)
        val source = allForMouseButtonCount(mouseButtonCount)
        if (query.isEmpty()) return source
        val ranked = source.map { it to distance(clean(it), query) }
            .filter { clean(it.first).contains(query) || it.second <= max(3, query.length / 3) }
            .sortedWith(compareBy<Pair<String, Int>> { it.second }.thenBy { it.first })
            .map { it.first }
        return if (ranked.isEmpty()) source else ranked
    }

    private fun clean(value: String): String = value.trim().lowercase(Locale.US)
        .replace(Regex("\\s+"), " ")
        .replace("-", " ")
        .replace("_", " ")

    private fun distance(a: String, b: String): Int {
        if (a == b) return 0
        val previous = IntArray(b.length + 1) { it }
        val current = IntArray(b.length + 1)
        for (i in a.indices) {
            current[0] = i + 1
            for (j in b.indices) {
                current[j + 1] = minOf(
                    current[j] + 1,
                    previous[j + 1] + 1,
                    previous[j] + if (a[i] == b[j]) 0 else 1,
                )
            }
            for (j in previous.indices) previous[j] = current[j]
        }
        return previous[b.length]
    }
}
