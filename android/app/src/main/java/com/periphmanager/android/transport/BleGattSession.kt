package com.periphmanager.android.transport

import java.io.Closeable
import java.io.IOException

interface BleGattSession : Closeable {
    val mtu: Int

    @Throws(IOException::class)
    fun writeAll(chunks: List<ByteArray>, timeoutMs: Int)
}
