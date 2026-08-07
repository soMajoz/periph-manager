package com.periphmanager.android.transport

import java.nio.charset.StandardCharsets

sealed interface ControllerEvent {
    val bootId: Int
    val sequence: Int
}

data class RuntimeEvent(
    override val bootId: Int,
    override val sequence: Int,
    val snapshot: Boolean,
    val macroEnabled: Boolean,
    val streaming: Boolean,
    val activeProfile: String,
    val crouching: Boolean,
    val keyboardCrouch: Boolean,
    val keyboardAds: Boolean,
) : ControllerEvent

data class ParameterEvent(
    override val bootId: Int,
    override val sequence: Int,
    val key: String,
    val value: String,
) : ControllerEvent

data class MetadataEvent(
    override val bootId: Int,
    override val sequence: Int,
    val changed: String,
) : ControllerEvent

data class HostEvent(
    override val bootId: Int,
    override val sequence: Int,
    val ready: Boolean,
    val mouseActive: Boolean,
    val address: Int,
    val interfaceNumber: Int,
    val buttonCount: Int,
    val eventCount: Long,
) : ControllerEvent

data class RawControllerEvent(
    override val bootId: Int,
    override val sequence: Int,
    val type: String,
    val fields: Map<String, String>,
) : ControllerEvent

object ControllerEventParser {
    fun parse(line: String): ControllerEvent {
        val fields = line.trim().split(Regex("\\s+"))
        require(fields.size >= 5 && fields[0] == "PM1" && fields[1] == "EVENT") { "Unexpected controller event: $line" }
        val boot = fields[2].requiredField("boot").toIntOrNull() ?: error("Invalid event boot")
        val sequence = fields[3].requiredField("seq").toIntOrNull() ?: error("Invalid event sequence")
        val type = fields[4].requiredField("type")
        val values = fields.drop(5).mapNotNull { token ->
            val separator = token.indexOf('=')
            if (separator <= 0) null else token.substring(0, separator) to token.substring(separator + 1)
        }.toMap()
        return when (type) {
            "runtime" -> RuntimeEvent(
                bootId = boot,
                sequence = sequence,
                snapshot = values["mode"] == "snapshot",
                macroEnabled = values.bool("enabled"),
                streaming = values.bool("streaming"),
                activeProfile = values["active_b64"].decodeBase64(),
                crouching = values.bool("crouch"),
                keyboardCrouch = values.bool("k_crouch"),
                keyboardAds = values.bool("k_ads"),
            )
            "param" -> ParameterEvent(boot, sequence, values["key_b64"].decodeBase64(), values["value_b64"].decodeBase64())
            "metadata" -> MetadataEvent(boot, sequence, values["changed"].orEmpty())
            "host" -> HostEvent(
                bootId = boot,
                sequence = sequence,
                ready = values.bool("ready"),
                mouseActive = values.bool("active"),
                address = values["addr"]?.toIntOrNull() ?: 0,
                interfaceNumber = values["iface"]?.toIntOrNull() ?: 0,
                buttonCount = values["buttons"]?.toIntOrNull() ?: 0,
                eventCount = values["events"]?.toLongOrNull() ?: 0,
            )
            else -> RawControllerEvent(boot, sequence, type, values)
        }
    }

    private fun String.requiredField(key: String): String = removePrefix("$key=").also {
        require(it != this) { "Missing event field: $key" }
    }

    private fun Map<String, String>.bool(key: String): Boolean = when (this[key]) {
        "1" -> true
        "0" -> false
        else -> error("Invalid controller event boolean: $key")
    }

    private fun String?.decodeBase64(): String {
        require(!isNullOrEmpty()) { "Missing Base64 controller event field" }
        return String(decodeBase64Bytes(this), StandardCharsets.UTF_8)
    }

    // Keep the wire parser independent from android.util.Base64 so the same
    // golden-frame tests run on the plain JVM (and on API 23 devices).
    private fun decodeBase64Bytes(encoded: String): ByteArray {
        val alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
        val clean = encoded.filterNot { it == '=' || it.isWhitespace() }
        require(clean.length % 4 != 1) { "Invalid Base64 controller event field" }
        val out = ArrayList<Byte>((clean.length * 3) / 4)
        var buffer = 0
        var bits = 0
        clean.forEach { ch ->
            val value = alphabet.indexOf(ch)
            require(value >= 0) { "Invalid Base64 controller event field" }
            buffer = (buffer shl 6) or value
            bits += 6
            if (bits >= 8) {
                bits -= 8
                out += ((buffer shr bits) and 0xff).toByte()
            }
        }
        return out.toByteArray()
    }
}

enum class SequenceObservation { FIRST, CONTIGUOUS, DUPLICATE, BOOT_CHANGED, GAP }

class EventSequenceTracker {
    private var bootId: Int? = null
    private var sequence: Int? = null

    fun seedIfEmpty(nextBootId: Int, nextSequence: Int) {
        if (bootId == null) {
            bootId = nextBootId
            sequence = nextSequence
        }
    }

    fun observe(nextBootId: Int, nextSequence: Int): SequenceObservation {
        val observation = when {
            bootId == null -> SequenceObservation.FIRST
            bootId != nextBootId -> SequenceObservation.BOOT_CHANGED
            sequence == nextSequence -> SequenceObservation.DUPLICATE
            sequence != null && nextSequence == sequence!! + 1 -> SequenceObservation.CONTIGUOUS
            else -> SequenceObservation.GAP
        }
        if (observation != SequenceObservation.DUPLICATE) {
            bootId = nextBootId
            sequence = nextSequence
        }
        return observation
    }
}
