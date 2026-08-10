package com.periphmanager.android.transport

import java.io.IOException
import java.util.concurrent.atomic.AtomicBoolean

class BlePm1Duplex(
    private val session: BleGattSession,
    private val incoming: BleStreamBuffer,
) : Pm1Duplex {
    private val closed = AtomicBoolean(false)

    override val label: String = "BLE"

    override fun read(buffer: ByteArray, timeoutMs: Int): Int {
        if (closed.get()) throw IOException("BLE controller connection is closed")
        return incoming.read(buffer, timeoutMs)
    }

    override fun write(bytes: ByteArray, timeoutMs: Int) {
        if (closed.get()) throw IOException("BLE controller connection is closed")
        try {
            session.writeAll(splitBleWrite(bytes, session.mtu), timeoutMs)
        } catch (error: IOException) {
            close()
            throw error
        }
    }

    override fun close() {
        if (!closed.compareAndSet(false, true)) return
        incoming.close()
        session.close()
    }
}
