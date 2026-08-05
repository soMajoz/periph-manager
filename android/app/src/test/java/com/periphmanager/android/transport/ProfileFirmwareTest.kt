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

        assertEquals(1, firmware.profiles.size)
        assertEquals("AK47", firmware.profiles.single().id)
        assertEquals("AK-47", firmware.profiles.single().label)
        assertEquals(0x0FFF, firmware.profiles.single().capabilities)
    }

    private fun packageBytes(): ByteArray {
        val id = "AK47".toByteArray(Charsets.US_ASCII)
        val label = "AK-47".toByteArray(Charsets.US_ASCII)
        val payload = ByteBuffer.allocate(20 + id.size + label.size + 8)
            .order(ByteOrder.LITTLE_ENDIAN)
            .apply {
                put(id.size.toByte())
                put(label.size.toByte())
                put(0)
                put(0)
                putShort(1)
                putShort(30)
                putFloat(133f)
                putFloat(8f)
                putShort(0x0FFF.toShort())
                putShort(0)
                put(id)
                put(label)
                putFloat(-1.5f)
                putFloat(12f)
            }
            .array()
        val crc = CRC32().apply { update(payload) }.value
        return ByteBuffer.allocate(16 + payload.size)
            .order(ByteOrder.LITTLE_ENDIAN)
            .apply {
                put(byteArrayOf('P'.code.toByte(), 'M'.code.toByte(), 'F'.code.toByte(), 'W'.code.toByte()))
                putShort(2)
                putShort(1)
                putInt(payload.size)
                putInt(crc.toInt())
                put(payload)
            }
            .array()
    }
}
