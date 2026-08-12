package com.periphmanager.android.state

import java.util.zip.CRC32

const val GAMEPAD_MAPPING_VERSION = 2
const val GAMEPAD_MAPPING_LEGACY_VERSION = 1
const val GAMEPAD_MAPPING_MAX_ENTRIES = 64
const val GAMEPAD_MAPPING_MAX_BYTES = 216

data class GamepadTargetId(val value: Int) {
    init {
        require(value in 1..26) { "Invalid gamepad target ID: $value" }
    }
}

data class GamepadSourceId(val value: Int) {
    init {
        require(
            value in 0x0004..0x00e7 ||
                value in 0x0101..0x0108 ||
                value in 0x0201..0x0204 ||
                value == 0x0301,
        ) { "Invalid gamepad source ID: $value" }
    }
}

data class GamepadMappingEntry(
    val target: GamepadTargetId,
    val source: GamepadSourceId,
)

data class GamepadMappingSnapshot(
    val version: Int,
    val revision: Long,
    val entries: List<GamepadMappingEntry>,
    val sensitivityQ8_8: Int,
    val deadzone: Int,
    val curveQ8_8: Int,
    val radialMax: Int,
    val flags: Int,
    val inventoryMouseTargets: List<Int> = listOf(1, 2, 0, 0, 0, 0, 0, 0),
)

enum class GamepadMutationOperation(val wireId: Int) {
    ADD(0),
    REMOVE(1),
    CLEAR_TARGET(2),
    RESET_DEFAULTS(3),
    SET_SENSITIVITY(4),
    REPLACE_TARGET(6),
    SET_INVENTORY_MOUSE(7),
    RESET_INVENTORY_MOUSE(8),
}

data class GamepadMutation(
    val expectedRevision: Long,
    val operation: GamepadMutationOperation,
    val target: GamepadTargetId? = null,
    val source: GamepadSourceId? = null,
    val value: Int? = null,
) {
    init {
        require(expectedRevision in 0..0xffff_ffffL) { "Invalid gamepad mapping revision" }
        when (operation) {
            GamepadMutationOperation.ADD, GamepadMutationOperation.REMOVE,
            GamepadMutationOperation.REPLACE_TARGET,
            ->
                require(target != null && source != null && value == null) { "Mapping entry mutation requires target and source" }
            GamepadMutationOperation.CLEAR_TARGET ->
                require(target != null && source == null && value == null) { "Clear mutation requires only a target" }
            GamepadMutationOperation.RESET_DEFAULTS ->
                require(target == null && source == null && value == null) { "Reset mutation has no target or source" }
            GamepadMutationOperation.SET_INVENTORY_MOUSE ->
                require(source?.value in 0x0101..0x0108 && value == null) { "Inventory mapping requires a mouse button" }
            GamepadMutationOperation.RESET_INVENTORY_MOUSE ->
                require(target == null && source == null && value == null) { "Inventory reset has no target or source" }
            GamepadMutationOperation.SET_SENSITIVITY ->
                require(target == null && source == null && value in 16..8192) { "Invalid camera sensitivity" }
        }
    }

    fun command(): String =
        "ZK $expectedRevision ${operation.wireId} ${target?.value ?: 0} ${source?.value ?: value ?: 0}"

    companion object {
        fun add(expectedRevision: Long, target: GamepadTargetId, source: GamepadSourceId) =
            GamepadMutation(expectedRevision, GamepadMutationOperation.ADD, target, source)

        fun remove(expectedRevision: Long, target: GamepadTargetId, source: GamepadSourceId) =
            GamepadMutation(expectedRevision, GamepadMutationOperation.REMOVE, target, source)

        fun replaceTarget(expectedRevision: Long, target: GamepadTargetId, source: GamepadSourceId) =
            GamepadMutation(expectedRevision, GamepadMutationOperation.REPLACE_TARGET, target, source)

        fun clearTarget(expectedRevision: Long, target: GamepadTargetId) =
            GamepadMutation(expectedRevision, GamepadMutationOperation.CLEAR_TARGET, target)

        fun resetDefaults(expectedRevision: Long) =
            GamepadMutation(expectedRevision, GamepadMutationOperation.RESET_DEFAULTS)

        fun setSensitivity(expectedRevision: Long, value: Int) =
            GamepadMutation(expectedRevision, GamepadMutationOperation.SET_SENSITIVITY, value = value)

        fun setInventoryMouse(expectedRevision: Long, source: GamepadSourceId, target: GamepadTargetId?) =
            GamepadMutation(expectedRevision, GamepadMutationOperation.SET_INVENTORY_MOUSE, target, source)

        fun resetInventoryMouse(expectedRevision: Long) =
            GamepadMutation(expectedRevision, GamepadMutationOperation.RESET_INVENTORY_MOUSE)

    }
}

sealed interface GamepadMappingConfirmation {
    data object Unavailable : GamepadMappingConfirmation
    data class Confirmed(val revision: Long) : GamepadMappingConfirmation
    data class Pending(val revision: Long) : GamepadMappingConfirmation
    data class Rejected(val revision: Long?, val error: String) : GamepadMappingConfirmation
    data class RefreshRequired(val revision: Long?) : GamepadMappingConfirmation
}

class GamepadMappingModel {
    var confirmed: GamepadMappingSnapshot? = null
        private set
    var confirmation: GamepadMappingConfirmation = GamepadMappingConfirmation.Unavailable
        private set
    var needsRefresh: Boolean = true
        private set

    fun acceptSnapshot(snapshot: GamepadMappingSnapshot): Boolean {
        val current = confirmed
        if (current != null && snapshot.revision == current.revision) {
            if (current != snapshot || confirmation is GamepadMappingConfirmation.Pending) return false
            confirmation = GamepadMappingConfirmation.Confirmed(snapshot.revision)
            needsRefresh = false
            return true
        }
        if (current != null && !revisionIsNewer(snapshot.revision, current.revision)) return false
        val pending = (confirmation as? GamepadMappingConfirmation.Pending)?.revision
        confirmed = snapshot
        confirmation = if (pending != null && pending != snapshot.revision) {
            GamepadMappingConfirmation.Rejected(
                snapshot.revision,
                "Gamepad mapping mutation was superseded by revision ${snapshot.revision}.",
            )
        } else {
            GamepadMappingConfirmation.Confirmed(snapshot.revision)
        }
        needsRefresh = false
        return true
    }

    fun beginMutation(expectedRevision: Long): Long {
        check(confirmation !is GamepadMappingConfirmation.Pending) {
            "A gamepad mapping mutation is already awaiting confirmation."
        }
        check(!needsRefresh) { "Gamepad mapping must be refreshed before mutation." }
        val current = checkNotNull(confirmed) { "Gamepad mapping has not been synchronized." }
        check(current.revision == expectedRevision) {
            "Stale gamepad mapping revision: expected $expectedRevision, confirmed ${current.revision}."
        }
        check(expectedRevision < 0xffff_ffffL) { "Gamepad mapping revision overflow." }
        val next = expectedRevision + 1
        confirmation = GamepadMappingConfirmation.Pending(next)
        return next
    }

    fun transientTimeout() = Unit

    fun rejectPending(error: String) {
        confirmation = GamepadMappingConfirmation.Rejected(confirmed?.revision, error)
    }

    fun markEventGap() {
        needsRefresh = true
        confirmation = GamepadMappingConfirmation.RefreshRequired(confirmed?.revision)
    }

    fun replaceSession() {
        confirmed = null
        confirmation = GamepadMappingConfirmation.Unavailable
        needsRefresh = true
    }

    private fun revisionIsNewer(candidate: Long, current: Long): Boolean {
        val distance = (candidate - current) and 0xffff_ffffL
        return distance != 0L && distance < 0x8000_0000L
    }
}

object GamepadMappingCodec {
    private const val HEADER_BYTES = 6
    private const val ENTRY_BYTES = 3
    private const val LEGACY_TUNING_BYTES = 10
    private const val INVENTORY_MOUSE_BUTTONS = 8
    private const val TUNING_BYTES = LEGACY_TUNING_BYTES + INVENTORY_MOUSE_BUTTONS

    fun decodeResponse(line: String): GamepadMappingSnapshot {
        val fields = line.trim().split(Regex("\\s+"))
        require(fields.size == 5 && fields[0] == "PM1" && fields[1] == "ZJ") {
            "Unexpected gamepad mapping response: $line"
        }
        val revision = fields[2].toLongOrNull()
        require(revision != null && revision in 0..0xffff_ffffL) { "Invalid gamepad mapping revision" }
        val checksum = fields[3].toLongOrNull()
        require(checksum != null && checksum in 0..0xffff_ffffL) { "Invalid gamepad mapping checksum" }
        return decodeEnvelope(revision, checksum, fields[4])
    }

    fun decodeEnvelope(revision: Long, checksum: Long, encoded: String): GamepadMappingSnapshot {
        val bytes = decodeBase64(encoded)
        require(CRC32().apply { update(bytes) }.value == checksum) { "Gamepad mapping checksum mismatch" }
        val snapshot = decodePayload(bytes)
        require(snapshot.revision == revision) { "Gamepad mapping envelope revision mismatch" }
        return snapshot
    }

    fun decodePayload(bytes: ByteArray): GamepadMappingSnapshot {
        require(bytes.size in (HEADER_BYTES + TUNING_BYTES)..GAMEPAD_MAPPING_MAX_BYTES) {
            "Gamepad mapping snapshot has an invalid length"
        }
        val version = u8(bytes[0])
        require(version == GAMEPAD_MAPPING_VERSION || version == GAMEPAD_MAPPING_LEGACY_VERSION) {
            "Unsupported gamepad mapping version"
        }
        val count = u8(bytes[5])
        require(count <= GAMEPAD_MAPPING_MAX_ENTRIES) { "Gamepad mapping contains too many entries" }
        val tuningBytes = if (version == GAMEPAD_MAPPING_LEGACY_VERSION) LEGACY_TUNING_BYTES else TUNING_BYTES
        val expected = HEADER_BYTES + count * ENTRY_BYTES + tuningBytes
        require(bytes.size == expected) { "Gamepad mapping entry count does not match its length" }

        val entries = ArrayList<GamepadMappingEntry>(count)
        var offset = HEADER_BYTES
        repeat(count) {
            entries += GamepadMappingEntry(
                GamepadTargetId(u8(bytes[offset])),
                GamepadSourceId(u16(bytes, offset + 1)),
            )
            offset += ENTRY_BYTES
        }
        val sensitivity = u16(bytes, offset)
        val deadzone = u16(bytes, offset + 2)
        val curve = u16(bytes, offset + 4)
        val radialMax = u16(bytes, offset + 6)
        val flags = u8(bytes[offset + 8])
        val reserved = u8(bytes[offset + 9])
        val inventoryMouseTargets = if (version == GAMEPAD_MAPPING_LEGACY_VERSION) {
            listOf(1, 2, 0, 0, 0, 0, 0, 0)
        } else {
            (0 until INVENTORY_MOUSE_BUTTONS).map { u8(bytes[offset + LEGACY_TUNING_BYTES + it]) }
        }
        require(sensitivity in 16..8192 && curve in 64..512) { "Invalid gamepad mapping tuning" }
        require(radialMax in 1..Short.MAX_VALUE && deadzone <= radialMax) { "Invalid gamepad mapping range" }
        require(flags and 0xfc == 0 && reserved == 0 && inventoryMouseTargets.all { it in 0..26 }) {
            "Invalid gamepad mapping flags"
        }
        return GamepadMappingSnapshot(
            version = GAMEPAD_MAPPING_VERSION,
            revision = u32(bytes, 1),
            entries = entries,
            sensitivityQ8_8 = sensitivity,
            deadzone = deadzone,
            curveQ8_8 = curve,
            radialMax = radialMax,
            flags = flags,
            inventoryMouseTargets = inventoryMouseTargets,
        )
    }

    private fun decodeBase64(encoded: String): ByteArray {
        val alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
        val clean = encoded.filterNot { it == '=' || it.isWhitespace() }
        require(clean.isNotEmpty() && clean.length % 4 != 1) { "Invalid gamepad mapping Base64" }
        val output = ArrayList<Byte>((clean.length * 3) / 4)
        var buffer = 0
        var bits = 0
        clean.forEach { character ->
            val value = alphabet.indexOf(character)
            require(value >= 0) { "Invalid gamepad mapping Base64" }
            buffer = (buffer shl 6) or value
            bits += 6
            if (bits >= 8) {
                bits -= 8
                output += ((buffer shr bits) and 0xff).toByte()
            }
        }
        return output.toByteArray()
    }

    private fun u8(value: Byte): Int = value.toInt() and 0xff

    private fun u16(bytes: ByteArray, offset: Int): Int =
        u8(bytes[offset]) or (u8(bytes[offset + 1]) shl 8)

    private fun u32(bytes: ByteArray, offset: Int): Long =
        u8(bytes[offset]).toLong() or
            (u8(bytes[offset + 1]).toLong() shl 8) or
            (u8(bytes[offset + 2]).toLong() shl 16) or
            (u8(bytes[offset + 3]).toLong() shl 24)
}

fun targetLabel(target: GamepadTargetId): String = when (target.value) {
    1 -> "A"
    2 -> "B"
    3 -> "X"
    4 -> "Y"
    5 -> "Left bumper"
    6 -> "Right bumper"
    7 -> "Left trigger"
    8 -> "Right trigger"
    9 -> "Back"
    10 -> "Start"
    11 -> "Guide"
    12 -> "D-pad up"
    13 -> "D-pad down"
    14 -> "D-pad left"
    15 -> "D-pad right"
    16 -> "Left stick click"
    17 -> "Right stick click"
    18 -> "Left stick up"
    19 -> "Left stick down"
    20 -> "Left stick left"
    21 -> "Left stick right"
    22 -> "Right stick up"
    23 -> "Right stick down"
    24 -> "Right stick left"
    25 -> "Right stick right"
    26 -> "Right stick · Mouse X/Y"
    else -> error("Invalid gamepad target")
}

fun sourceLabel(source: GamepadSourceId): String {
    val value = source.value
    if (value in 0x0004..0x001d) return "Keyboard ${('A'.code + value - 0x0004).toChar()}"
    if (value in 0x001e..0x0027) {
        return "Keyboard ${listOf("1", "2", "3", "4", "5", "6", "7", "8", "9", "0")[value - 0x001e]}"
    }
    keyboardUsageLabel(value)?.let { return "Keyboard $it" }
    return when (value) {
        in 0x0101..0x0108 -> "Mouse ${value - 0x0100}"
        0x0201 -> "Wheel up"
        0x0202 -> "Wheel down"
        0x0203 -> "Wheel left"
        0x0204 -> "Wheel right"
        0x0301 -> "Mouse X/Y"
        else -> "Keyboard usage 0x${value.toString(16).uppercase().padStart(2, '0')}"
    }
}

private fun keyboardUsageLabel(value: Int): String? = when (value) {
    0x0028 -> "Enter"
    0x0029 -> "Escape"
    0x002a -> "Backspace"
    0x002b -> "Tab"
    0x002c -> "Space"
    0x0039 -> "Caps Lock"
    in 0x003a..0x0045 -> "F${value - 0x0039}"
    0x004f -> "Right arrow"
    0x0050 -> "Left arrow"
    0x0051 -> "Down arrow"
    0x0052 -> "Up arrow"
    0x00e0 -> "Left Ctrl"
    0x00e1 -> "Left Shift"
    0x00e2 -> "Left Alt"
    0x00e3 -> "Left GUI"
    0x00e4 -> "Right Ctrl"
    0x00e5 -> "Right Shift"
    0x00e6 -> "Right Alt"
    0x00e7 -> "Right GUI"
    else -> null
}
