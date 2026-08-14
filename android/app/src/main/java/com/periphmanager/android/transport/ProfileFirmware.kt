package com.periphmanager.android.transport

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.CRC32

/** Parsed representation of the same validated PMFW package used by desktop. */
data class ProfileFirmware(
    val raw: ByteArray,
    val profiles: List<FirmwareProfile>,
) {
    val sizeBytes: Int get() = raw.size
}

data class FirmwareProfile(
    val id: String,
    val label: String,
    val semiAuto: Boolean,
    val capabilities: Int,
    val patternPoints: Int,
    val shots: Int,
    val shotPeriodMs: Float,
    val attackMs: Float,
    val points: List<FirmwareVectorPoint> = emptyList(),
)

data class FirmwareVectorPoint(val x: Float, val y: Float)

object ProfileFirmwareParser {
    private const val HEADER_BYTES = 16
    private const val PROFILE_HEADER_BYTES = 20
    private const val MAX_PROFILES = 64
    private const val MAX_NAME_BYTES = 48
    private const val MAX_PATTERN_POINTS = 512
    private const val MAX_SHOTS = 512

    fun parse(bytes: ByteArray): ProfileFirmware {
        require(bytes.size >= HEADER_BYTES) { "Profile firmware is shorter than its header" }
        require(bytes.copyOfRange(0, 4).contentEquals(byteArrayOf('P'.code.toByte(), 'M'.code.toByte(), 'F'.code.toByte(), 'W'.code.toByte()))) {
            "Unsupported profile firmware signature"
        }
        // The four-byte ASCII signature occupies offsets 0..3. The binary
        // PMFW header starts at offset 4: version, profile count, payload
        // length, and payload CRC. Reading from offset zero made every valid
        // package appear to have version 0x5746 ("FW").
        val header = ByteBuffer.wrap(bytes, 4, 12).order(ByteOrder.LITTLE_ENDIAN)
        require(header.short.toInt() and 0xFFFF == 2) { "Unsupported PMFW version" }
        val profileCount = header.short.toInt() and 0xFFFF
        require(profileCount in 1..MAX_PROFILES) { "Invalid PMFW profile count" }
        val payloadLength = header.int.toLong() and 0xFFFF_FFFFL
        val expectedCrc = header.int.toLong() and 0xFFFF_FFFFL
        require(payloadLength == (bytes.size - HEADER_BYTES).toLong()) { "PMFW payload length mismatch" }
        val payload = bytes.copyOfRange(HEADER_BYTES, bytes.size)
        val crc = CRC32().apply { update(payload) }.value
        require(crc == expectedCrc) { "PMFW checksum mismatch" }

        val profiles = ArrayList<FirmwareProfile>(profileCount)
        var cursor = 0
        repeat(profileCount) {
            require(cursor + PROFILE_HEADER_BYTES <= payload.size) { "PMFW ended inside profile header" }
            // ByteBuffer absolute offsets are relative to the buffer itself,
            // not to wrap(array, offset, length). Slice so getShort(4), etc.
            // address the current profile header instead of profile zero.
            val profileHeader = ByteBuffer.wrap(payload, cursor, PROFILE_HEADER_BYTES)
                .slice()
                .order(ByteOrder.LITTLE_ENDIAN)
            val idLength = payload[cursor].toInt() and 0xFF
            val labelLength = payload[cursor + 1].toInt() and 0xFF
            val semiAuto = payload[cursor + 2].toInt() and 1 != 0
            val patternPoints = profileHeader.getShort(4).toInt() and 0xFFFF
            val shots = profileHeader.getShort(6).toInt() and 0xFFFF
            val shotPeriodMs = profileHeader.getFloat(8)
            val attackMs = profileHeader.getFloat(12)
            val capabilities = profileHeader.getShort(16).toInt() and 0xFFFF
            require(idLength in 1..MAX_NAME_BYTES && labelLength in 0..MAX_NAME_BYTES) { "Invalid PMFW profile name" }
            require(patternPoints in 1..MAX_PATTERN_POINTS && shots in 1..MAX_SHOTS) { "Invalid PMFW pattern" }
            require(shotPeriodMs.isFinite() && shotPeriodMs > 0f && attackMs.isFinite() && attackMs > 0f) { "Invalid PMFW timing" }
            cursor += PROFILE_HEADER_BYTES
            require(cursor + idLength + labelLength + patternPoints * 8 <= payload.size) { "PMFW profile is truncated" }
            val id = payload.copyOfRange(cursor, cursor + idLength).toString(Charsets.US_ASCII)
            cursor += idLength
            val label = payload.copyOfRange(cursor, cursor + labelLength).toString(Charsets.US_ASCII).ifEmpty { id }
            cursor += labelLength
            require(profiles.none { it.id.equals(id, ignoreCase = true) }) { "Duplicate PMFW profile: $id" }
            val pointBuffer = ByteBuffer.wrap(payload, cursor, patternPoints * 8)
                .slice()
                .order(ByteOrder.LITTLE_ENDIAN)
            val points = ArrayList<FirmwareVectorPoint>(patternPoints)
            repeat(patternPoints) {
                val x = pointBuffer.float
                val y = pointBuffer.float
                require(x.isFinite() && y.isFinite()) { "PMFW contains a non-finite point in $id" }
                points += FirmwareVectorPoint(x, y)
            }
            cursor += patternPoints * 8
            profiles += FirmwareProfile(id, label, semiAuto, capabilities, patternPoints, shots, shotPeriodMs, attackMs, points)
        }
        require(cursor == payload.size) { "PMFW has trailing bytes" }
        return ProfileFirmware(bytes.copyOf(), profiles)
    }
}
