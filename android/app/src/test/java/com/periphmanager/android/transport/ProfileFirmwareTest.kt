package com.periphmanager.android.transport

import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.zip.CRC32
import kotlin.test.Test
import kotlin.test.assertEquals

class ProfileFirmwareTest {
    @Test
    fun parsesVersionAndProfileMetadataFromTheCanonicalHeaderOffsets() {
        val bytes = packageBytes()
        val firmware = ProfileFirmwareParser.parse(bytes)

        assertEquals(2, firmware.profiles.size)
        assertEquals("AK47", firmware.profiles[0].id)
        assertEquals("AK-47", firmware.profiles[0].label)
        assertEquals(0x0FFF, firmware.profiles[0].capabilities)
        assertEquals("SAR", firmware.profiles[1].id)
        assertEquals("Semi Rifle", firmware.profiles[1].label)
        assertEquals(true, firmware.profiles[1].semiAuto)
        assertEquals(0x0103, firmware.profiles[1].capabilities)
        assertEquals(2, firmware.profiles[1].patternPoints)
        assertEquals(FirmwareVectorPoint(0.5f, 3f), firmware.profiles[1].points[0])
        assertEquals(FirmwareVectorPoint(-0.25f, 4f), firmware.profiles[1].points[1])
    }

    private fun packageBytes(): ByteArray {
        val payload = profileBytes("AK47", "AK-47", false, 0x0FFF, 30, listOf(-1.5f to 12f)) +
            profileBytes("SAR", "Semi Rifle", true, 0x0103, 5, listOf(0.5f to 3f, -0.25f to 4f))
        val crc = CRC32().apply { update(payload) }.value
        return ByteBuffer.allocate(16 + payload.size)
            .order(ByteOrder.LITTLE_ENDIAN)
            .apply {
                put(byteArrayOf('P'.code.toByte(), 'M'.code.toByte(), 'F'.code.toByte(), 'W'.code.toByte()))
                putShort(2)
                putShort(2)
                putInt(payload.size)
                putInt(crc.toInt())
                put(payload)
            }
            .array()
    }

    private fun profileBytes(
        idText: String,
        labelText: String,
        semiAuto: Boolean,
        capabilities: Int,
        shots: Int,
        points: List<Pair<Float, Float>>,
    ): ByteArray {
        val id = idText.toByteArray(Charsets.US_ASCII)
        val label = labelText.toByteArray(Charsets.US_ASCII)
        return ByteBuffer.allocate(20 + id.size + label.size + points.size * 8)
            .order(ByteOrder.LITTLE_ENDIAN)
            .apply {
                put(id.size.toByte())
                put(label.size.toByte())
                put(if (semiAuto) 1 else 0)
                put(0)
                putShort(points.size.toShort())
                putShort(shots.toShort())
                putFloat(133f)
                putFloat(8f)
                putShort(capabilities.toShort())
                putShort(0)
                put(id)
                put(label)
                points.forEach { (x, y) ->
                    putFloat(x)
                    putFloat(y)
                }
            }
            .array()
    }
}
