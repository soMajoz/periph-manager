package com.periphmanager.android.transport

import java.io.IOException
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class BleStreamBufferTest {
    @Test
    fun mtu23SplitsAtTwentyPayloadBytes() {
        val bytes = ByteArray(45) { it.toByte() }
        val chunks = splitBleWrite(bytes, 23)

        assertEquals(listOf(20, 20, 5), chunks.map(ByteArray::size))
        assertContentEquals(bytes, chunks.fold(ByteArray(0)) { all, chunk -> all + chunk })
    }

    @Test
    fun mtu256UsesFullAttributePayload() {
        val chunks = splitBleWrite(ByteArray(600) { it.toByte() }, 256)
        assertEquals(listOf(253, 253, 94), chunks.map(ByteArray::size))
        assertFailsWith<IllegalArgumentException> { splitBleWrite(ByteArray(1), 22) }
    }

    @Test
    fun readsPreserveNotificationBytesAcrossCallerBuffers() {
        val stream = BleStreamBuffer()
        assertTrue(stream.offer("abc".encodeToByteArray()))
        assertTrue(stream.offer("def\n".encodeToByteArray()))

        val first = ByteArray(2)
        assertEquals(2, stream.read(first, 50))
        assertContentEquals("ab".encodeToByteArray(), first)

        val rest = ByteArray(5)
        assertEquals(5, stream.read(rest, 50))
        assertContentEquals("cdef\n".encodeToByteArray(), rest)
    }

    @Test
    fun timeoutReturnsZeroWithoutClosingTheStream() {
        val stream = BleStreamBuffer()
        assertEquals(0, stream.read(ByteArray(8), 20))
        assertTrue(stream.offer(byteArrayOf(7)))
        val output = ByteArray(1)
        assertEquals(1, stream.read(output, 20))
        assertEquals(7, output[0])
    }

    @Test
    fun closeUnblocksReadAndRejectsLaterNotifications() {
        val stream = BleStreamBuffer()
        val entered = CountDownLatch(1)
        val executor = Executors.newSingleThreadExecutor()
        val result = executor.submit<Boolean> {
            entered.countDown()
            assertFailsWith<IOException> { stream.read(ByteArray(8), 10_000) }
            true
        }
        assertTrue(entered.await(1, TimeUnit.SECONDS))

        stream.close()

        assertTrue(result.get(1, TimeUnit.SECONDS))
        assertFalse(stream.offer(byteArrayOf(1, 2, 3)))
        assertFailsWith<IOException> { stream.read(ByteArray(1), 1) }
        executor.shutdownNow()
    }

    @Test
    fun duplexWritesSequentialMtuChunksAndClosesBothSides() {
        val session = RecordingGattSession(23)
        val incoming = BleStreamBuffer()
        val duplex = BlePm1Duplex(session, incoming)

        duplex.write(ByteArray(45) { it.toByte() }, 700)

        assertEquals("BLE", duplex.label)
        assertEquals(listOf(20, 20, 5), session.writes.single().first.map(ByteArray::size))
        assertEquals(700, session.writes.single().second)
        duplex.close()
        assertTrue(session.closed)
        assertFailsWith<IOException> { duplex.read(ByteArray(1), 1) }
        assertFailsWith<IOException> { duplex.write(byteArrayOf(1), 1) }
    }

    @Test
    fun anyGattWriteFailureClosesTheUntrustedByteStream() {
        val session = FailingGattSession()
        val duplex = BlePm1Duplex(session, BleStreamBuffer())

        assertFailsWith<IOException> { duplex.write("P\n".encodeToByteArray(), 100) }

        assertTrue(session.closed)
        assertFailsWith<IOException> { duplex.read(ByteArray(1), 1) }
        assertFailsWith<IOException> { duplex.write(byteArrayOf(1), 1) }
    }
}

private class RecordingGattSession(override val mtu: Int) : BleGattSession {
    val writes = mutableListOf<Pair<List<ByteArray>, Int>>()
    var closed = false

    override fun writeAll(chunks: List<ByteArray>, timeoutMs: Int) {
        if (closed) throw IOException("closed")
        writes += chunks.map(ByteArray::clone) to timeoutMs
    }

    override fun close() {
        closed = true
    }
}

private class FailingGattSession : BleGattSession {
    override val mtu: Int = 23
    var closed = false

    override fun writeAll(chunks: List<ByteArray>, timeoutMs: Int) {
        throw IOException("late GATT callback")
    }

    override fun close() {
        closed = true
    }
}
