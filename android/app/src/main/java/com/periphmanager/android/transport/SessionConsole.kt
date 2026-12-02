package com.periphmanager.android.transport

enum class SessionConsoleKind { TX, RX, INFO, WARN, ERROR }

data class SessionConsoleEntry(
    val sequence: Long,
    val elapsedMillis: Long,
    val kind: SessionConsoleKind,
    val text: String,
)

class SessionConsole {
    private val startedNanos = System.nanoTime()
    private val entries = ArrayDeque<SessionConsoleEntry>()
    private var nextSequence = 1L
    var onChanged: ((List<SessionConsoleEntry>) -> Unit)? = null

    @Synchronized
    fun push(kind: SessionConsoleKind, text: String) {
        if (kind != SessionConsoleKind.ERROR) return
        if (entries.size == MAX_ENTRIES) entries.removeFirst()
        entries.addLast(
            SessionConsoleEntry(
                sequence = nextSequence++,
                elapsedMillis = (System.nanoTime() - startedNanos) / 1_000_000L,
                kind = kind,
                text = text.take(MAX_TEXT),
            ),
        )
        onChanged?.invoke(entries.toList())
    }

    @Synchronized
    fun snapshot(): List<SessionConsoleEntry> = entries.toList()

    @Synchronized
    fun clear() {
        entries.clear()
        onChanged?.invoke(emptyList())
    }

    companion object {
        private const val MAX_ENTRIES = 4096
        private const val MAX_TEXT = 512
    }
}
