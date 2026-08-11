package com.periphmanager.android.transport

import com.periphmanager.android.state.GamepadMappingCodec
import com.periphmanager.android.state.GamepadMappingSnapshot
import com.periphmanager.android.state.GamepadSourceId
import com.periphmanager.android.state.GamepadTargetId
import java.nio.charset.StandardCharsets

sealed interface ControllerEvent {
    val bootId: Int
    val sequence: Int
}

enum class ControllerContext(val wireId: Int) {
    RUST(0),
    APEX(1);

    companion object {
        fun from(fields: Map<String, String>): ControllerContext =
            if (fields["ctx"] == "1" || fields["game"].equals("apex", true)) APEX else RUST
    }
}

enum class ControllerInputMode(val wireValue: String) {
    MOUSE("MOUSE"),
    JOYSTICK("JOYSTICK");

    companion object {
        fun from(value: String?): ControllerInputMode =
            if (value.equals("joystick", true)) JOYSTICK else MOUSE
    }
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
    val context: ControllerContext = ControllerContext.RUST,
    val inputMode: ControllerInputMode = ControllerInputMode.MOUSE,
) : ControllerEvent

data class ApexRuntimeEvent(
    override val bootId: Int,
    override val sequence: Int,
    val snapshot: Boolean,
    val inputMode: ControllerInputMode,
    val phase: Int,
    val jitterActive: Boolean,
    val armorArmed: Boolean,
    val leftButton: Boolean,
    val rightButton: Boolean,
    val shift: Boolean,
    val interact: Boolean,
    val jump: Boolean,
    val move: Boolean,
    val keysReleased: Boolean,
) : ControllerEvent

data class ParameterEvent(
    override val bootId: Int,
    override val sequence: Int,
    val key: String,
    val value: String,
    val context: ControllerContext = ControllerContext.RUST,
) : ControllerEvent

data class MetadataEvent(
    override val bootId: Int,
    override val sequence: Int,
    val changed: String,
    val context: ControllerContext = ControllerContext.RUST,
    val inputMode: ControllerInputMode = ControllerInputMode.MOUSE,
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
    val internalHeapBytes: Long = 0,
    val largestInternalBlockBytes: Long = 0,
    val dmaHeapBytes: Long = 0,
    val externalHeapBytes: Long = 0,
) : ControllerEvent

data class BindCaptureEvent(
    override val bootId: Int,
    override val sequence: Int,
    val token: Long,
    val usage: Int,
    val route: Int,
    val label: String,
) : ControllerEvent

data class GamepadCaptureEvent(
    override val bootId: Int,
    override val sequence: Int,
    val token: Long,
    val source: GamepadSourceId,
    val target: GamepadTargetId,
) : ControllerEvent

data class GamepadMappingEvent(
    override val bootId: Int,
    override val sequence: Int,
    val snapshot: GamepadMappingSnapshot,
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
        val context = ControllerContext.from(values)
        val inputMode = ControllerInputMode.from(values["input"])
        return when {
            type == "runtime" && context == ControllerContext.APEX -> ApexRuntimeEvent(
                bootId = boot,
                sequence = sequence,
                snapshot = values["mode"] == "snapshot",
                inputMode = inputMode,
                phase = values["phase"]?.toIntOrNull() ?: 0,
                jitterActive = values.bool("jitter"),
                armorArmed = values.bool("armor_armed"),
                leftButton = values.bool("lmb"),
                rightButton = values.bool("rmb"),
                shift = values.bool("shift"),
                interact = values.bool("e"),
                jump = values.bool("space"),
                move = values.bool("w"),
                keysReleased = values.bool("keys_released"),
            )
            type == "runtime" -> RuntimeEvent(
                bootId = boot,
                sequence = sequence,
                snapshot = values["mode"] == "snapshot",
                macroEnabled = values.bool("enabled"),
                streaming = values.bool("streaming"),
                activeProfile = values["active_b64"].decodeBase64(),
                crouching = values.bool("crouch"),
                keyboardCrouch = values.bool("k_crouch"),
                keyboardAds = values.bool("k_ads"),
                context = context,
                inputMode = inputMode,
            )
            type == "param" -> ParameterEvent(
                boot, sequence, values["key_b64"].decodeBase64(),
                values["value_b64"].decodeBase64(allowEmpty = true), context,
            )
            type == "metadata" -> MetadataEvent(
                boot, sequence, values["changed"].orEmpty(), context, inputMode,
            )
            type == "host" -> HostEvent(
                bootId = boot,
                sequence = sequence,
                ready = values.bool("ready"),
                mouseActive = values.bool("active"),
                address = values["addr"]?.toIntOrNull() ?: 0,
                interfaceNumber = values["iface"]?.toIntOrNull() ?: 0,
                buttonCount = values["buttons"]?.toIntOrNull() ?: 0,
                eventCount = values["events"]?.toLongOrNull() ?: 0,
                internalHeapBytes = values.nonNegativeLong("heap_int"),
                largestInternalBlockBytes = values.nonNegativeLong("heap_int_largest"),
                dmaHeapBytes = values.nonNegativeLong("heap_dma"),
                externalHeapBytes = values.nonNegativeLong("heap_ext"),
            )
            type == "ZL" -> GamepadMappingEvent(
                bootId = boot,
                sequence = sequence,
                snapshot = GamepadMappingCodec.decodeEnvelope(
                    values.requiredUnsignedLong("a"),
                    values.requiredUnsignedLong("b"),
                    values["d"].orEmpty(),
                ),
            )
            type == "ZG" && values["d"].orEmpty().isEmpty() -> GamepadCaptureEvent(
                bootId = boot,
                sequence = sequence,
                token = values.requiredUnsignedLong("a"),
                source = GamepadSourceId(values["b"]?.toIntOrNull() ?: error("Invalid gamepad source")),
                target = GamepadTargetId(values["c"]?.toIntOrNull() ?: error("Invalid gamepad target")),
            )
            type == "ZG" -> BindCaptureEvent(
                bootId = boot,
                sequence = sequence,
                token = values["a"]?.toLongOrNull() ?: error("Invalid capture token"),
                usage = values["b"]?.toIntOrNull() ?: error("Invalid capture usage"),
                route = values["c"]?.toIntOrNull() ?: error("Invalid capture route"),
                label = values["d"].decodeBase64(),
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

    private fun Map<String, String>.nonNegativeLong(key: String): Long {
        val encoded = this[key] ?: return 0L
        val value = encoded.toLongOrNull()
        require(value != null && value >= 0L) { "Invalid controller event integer: $key" }
        return value
    }

    private fun Map<String, String>.requiredUnsignedLong(key: String): Long {
        val value = this[key]?.toLongOrNull()
        require(value != null && value in 0..0xffff_ffffL) { "Invalid controller event integer: $key" }
        return value
    }

    private fun String?.decodeBase64(allowEmpty: Boolean = false): String {
        require(this != null && (allowEmpty || isNotEmpty())) { "Missing Base64 controller event field" }
        if (isEmpty()) return ""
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

enum class SequenceObservation { FIRST, CONTIGUOUS, DUPLICATE, STALE, BOOT_CHANGED, GAP }

class EventSequenceTracker {
    private var bootId: Int? = null
    private var sequence: Int? = null

    fun seed(nextBootId: Int, nextSequence: Int) {
        bootId = nextBootId
        sequence = nextSequence
    }

    fun observe(nextBootId: Int, nextSequence: Int): SequenceObservation {
        val observation = when {
            bootId == null -> SequenceObservation.FIRST
            bootId != nextBootId -> SequenceObservation.BOOT_CHANGED
            sequence == nextSequence -> SequenceObservation.DUPLICATE
            sequence != null && nextSequence == sequence!! + 1 -> SequenceObservation.CONTIGUOUS
            sequence != null && (nextSequence - sequence!!).toUInt() > Int.MAX_VALUE.toUInt() ->
                SequenceObservation.STALE
            else -> SequenceObservation.GAP
        }
        if (observation != SequenceObservation.DUPLICATE && observation != SequenceObservation.STALE) {
            bootId = nextBootId
            sequence = nextSequence
        }
        return observation
    }
}
