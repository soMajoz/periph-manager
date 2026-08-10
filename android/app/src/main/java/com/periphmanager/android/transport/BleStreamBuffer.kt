package com.periphmanager.android.transport

import java.io.Closeable
import java.io.IOException
import java.util.ArrayDeque
import java.util.concurrent.TimeUnit
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

class BleStreamBuffer(
    private val maximumBufferedBytes: Int = 128 * 1024,
) : Closeable {
    private val lock = ReentrantLock()
    private val dataAvailable = lock.newCondition()
    private val chunks = ArrayDeque<ByteArray>()
    private var headOffset = 0
    private var bufferedBytes = 0
    private var closed = false

    init {
        require(maximumBufferedBytes > 0)
    }

    fun offer(bytes: ByteArray): Boolean = lock.withLock {
        if (closed) return false
        if (bytes.isEmpty()) return true
        if (bytes.size > maximumBufferedBytes - bufferedBytes) return false
        chunks.addLast(bytes.copyOf())
        bufferedBytes += bytes.size
        dataAvailable.signal()
        true
    }

    @Throws(IOException::class)
    fun read(output: ByteArray, timeoutMs: Int): Int {
        require(timeoutMs >= 0)
        if (output.isEmpty()) return 0
        lock.withLock {
            var remainingNanos = TimeUnit.MILLISECONDS.toNanos(timeoutMs.toLong())
            while (bufferedBytes == 0 && !closed) {
                if (remainingNanos <= 0) return 0
                remainingNanos = try {
                    dataAvailable.awaitNanos(remainingNanos)
                } catch (_: InterruptedException) {
                    Thread.currentThread().interrupt()
                    throw IOException("BLE read interrupted")
                }
            }
            if (closed) throw IOException("BLE controller connection is closed")

            var copied = 0
            while (copied < output.size && chunks.isNotEmpty()) {
                val head = chunks.first()
                val count = minOf(output.size - copied, head.size - headOffset)
                head.copyInto(output, copied, headOffset, headOffset + count)
                copied += count
                headOffset += count
                bufferedBytes -= count
                if (headOffset == head.size) {
                    chunks.removeFirst()
                    headOffset = 0
                }
            }
            return copied
        }
    }

    override fun close() {
        lock.withLock {
            if (closed) return
            closed = true
            chunks.clear()
            headOffset = 0
            bufferedBytes = 0
            dataAvailable.signalAll()
        }
    }
}

fun splitBleWrite(bytes: ByteArray, mtu: Int): List<ByteArray> {
    require(mtu in 23..517) { "Invalid BLE ATT MTU: $mtu" }
    if (bytes.isEmpty()) return emptyList()
    val payload = mtu - 3
    val chunks = ArrayList<ByteArray>((bytes.size + payload - 1) / payload)
    var offset = 0
    while (offset < bytes.size) {
        val end = minOf(bytes.size, offset + payload)
        chunks += bytes.copyOfRange(offset, end)
        offset = end
    }
    return chunks
}
