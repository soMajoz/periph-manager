package com.periphmanager.android.transport

/** Strict RFC 4648 base64 without Android runtime dependencies. */
internal object PmBase64 {
    fun decode(value: String): ByteArray {
        require(value.length % 4 == 0) { "Invalid base64 length" }
        if (value.isEmpty()) return byteArrayOf()
        val padding = when {
            value.endsWith("==") -> 2
            value.endsWith('=') -> 1
            else -> 0
        }
        require(value.indexOf('=') < 0 || value.indexOf('=') == value.length - padding) {
            "Invalid base64 padding"
        }
        val output = ByteArray(value.length / 4 * 3 - padding)
        var outputIndex = 0
        for (offset in value.indices step 4) {
            val a = base64Value(value[offset])
            val b = base64Value(value[offset + 1])
            val c = if (value[offset + 2] == '=') 0 else base64Value(value[offset + 2])
            val d = if (value[offset + 3] == '=') 0 else base64Value(value[offset + 3])
            val bits = (a shl 18) or (b shl 12) or (c shl 6) or d
            if (outputIndex < output.size) output[outputIndex++] = (bits ushr 16).toByte()
            if (outputIndex < output.size) output[outputIndex++] = (bits ushr 8).toByte()
            if (outputIndex < output.size) output[outputIndex++] = bits.toByte()
        }
        return output
    }

    fun encode(value: ByteArray): String {
        if (value.isEmpty()) return ""
        return buildString((value.size + 2) / 3 * 4) {
            var offset = 0
            while (offset < value.size) {
                val remaining = value.size - offset
                val a = value[offset].toInt() and 0xff
                val b = if (remaining > 1) value[offset + 1].toInt() and 0xff else 0
                val c = if (remaining > 2) value[offset + 2].toInt() and 0xff else 0
                val bits = (a shl 16) or (b shl 8) or c
                append(ALPHABET[(bits ushr 18) and 0x3f])
                append(ALPHABET[(bits ushr 12) and 0x3f])
                append(if (remaining > 1) ALPHABET[(bits ushr 6) and 0x3f] else '=')
                append(if (remaining > 2) ALPHABET[bits and 0x3f] else '=')
                offset += 3
            }
        }
    }

    private fun base64Value(value: Char): Int {
        val decoded = if (value.code < REVERSE.size) REVERSE[value.code] else -1
        require(decoded >= 0) { "Invalid base64 character" }
        return decoded
    }

    private const val ALPHABET = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
    private val REVERSE = IntArray(128) { -1 }.also { reverse ->
        ALPHABET.forEachIndexed { index, value -> reverse[value.code] = index }
    }
}
