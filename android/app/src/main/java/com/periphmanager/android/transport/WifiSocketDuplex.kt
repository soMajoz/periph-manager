package com.periphmanager.android.transport

import java.io.IOException
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException
import java.util.concurrent.atomic.AtomicBoolean

class WifiSocketDuplex private constructor(
    private val socket: Socket,
    private val onClosed: () -> Unit,
) : Pm1Duplex {
    private val closed = AtomicBoolean(false)
    private val input = socket.getInputStream()
    private val output = socket.getOutputStream()

    override val label: String = "WI-FI / ${socket.inetAddress.hostAddress}"

    override fun read(buffer: ByteArray, timeoutMs: Int): Int {
        if (closed.get()) throw IOException("Wi-Fi controller connection is closed")
        socket.soTimeout = timeoutMs.coerceAtLeast(1)
        return try {
            val count = input.read(buffer)
            if (count < 0) throw IOException("Wi-Fi controller disconnected")
            count
        } catch (error: SocketTimeoutException) {
            0
        } catch (error: IOException) {
            close()
            throw error
        }
    }

    @Synchronized
    override fun write(bytes: ByteArray, timeoutMs: Int) {
        if (closed.get()) throw IOException("Wi-Fi controller connection is closed")
        try {
            output.write(bytes)
            output.flush()
        } catch (error: IOException) {
            close()
            throw error
        }
    }

    override fun close() {
        if (!closed.compareAndSet(false, true)) return
        runCatching { socket.close() }
        onClosed()
    }

    companion object {
        fun connect(info: NetworkAccessInfo, onClosed: () -> Unit): WifiSocketDuplex {
            val socket = Socket()
            socket.tcpNoDelay = true
            socket.keepAlive = true
            socket.connect(InetSocketAddress(info.host, info.port), 2_500)
            return WifiSocketDuplex(socket, onClosed)
        }
    }
}
