package com.periphmanager.android.transport

import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals

class Pm1BleOwnerTest {
    @Test
    fun ownerResetWritesOneOpaqueFrameWithoutWaitingForAReply() {
        val duplex = ResetRecordingDuplex()
        val client = Pm1Client(duplex)

        client.resetBleOwner()

        assertEquals(0, duplex.readCount)
        assertEquals(1, duplex.writes.size)
        assertEquals(listOf(8_000), duplex.writeTimeouts)
        assertContentEquals("YW\n".encodeToByteArray(), duplex.writes.single())
        client.close()
    }
}

private class ResetRecordingDuplex : Pm1Duplex {
    override val label: String = "BLE"
    val writes = mutableListOf<ByteArray>()
    val writeTimeouts = mutableListOf<Int>()
    var readCount = 0

    override fun read(buffer: ByteArray, timeoutMs: Int): Int {
        readCount += 1
        return 0
    }

    override fun write(bytes: ByteArray, timeoutMs: Int) {
        writes += bytes.copyOf()
        writeTimeouts += timeoutMs
    }

    override fun close() = Unit
}
