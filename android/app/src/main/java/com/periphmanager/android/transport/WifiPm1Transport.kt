package com.periphmanager.android.transport

import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

class WifiPm1Transport(private val listener: Listener) {
    interface Listener {
        fun onWifiConnected(client: Pm1Client)
        fun onWifiDisconnected(message: String)
    }

    private val running = AtomicBoolean(false)
    @Volatile private var accessInfo: NetworkAccessInfo? = null
    @Volatile private var activeClient: Pm1Client? = null
    private var worker: Thread? = null

    fun start(info: NetworkAccessInfo) {
        accessInfo = info
        if (!running.compareAndSet(false, true)) return
        worker = Thread({ connectionLoop() }, "pm1-wifi-transport").apply {
            isDaemon = true
            start()
        }
    }

    fun update(info: NetworkAccessInfo) {
        accessInfo = info
        activeClient?.close()
    }

    fun stop() {
        if (!running.compareAndSet(true, false)) return
        activeClient?.close()
        activeClient = null
        worker?.interrupt()
        worker = null
    }

    private fun connectionLoop() {
        var backoffMs = 500L
        while (running.get()) {
            val info = accessInfo
            if (info == null) {
                sleep(1_000)
                continue
            }
            val closed = CountDownLatch(1)
            try {
                val duplex = WifiSocketDuplex.connect(info) { closed.countDown() }
                val client = Pm1Client(duplex)
                activeClient = client
                backoffMs = 500
                listener.onWifiConnected(client)
                while (running.get() && !closed.await(500, TimeUnit.MILLISECONDS)) Unit
                client.close()
                activeClient = null
                if (running.get()) listener.onWifiDisconnected("Wi-Fi controller disconnected; reconnecting")
            } catch (_: InterruptedException) {
                break
            } catch (error: Exception) {
                activeClient = null
                if (running.get()) listener.onWifiDisconnected(error.message ?: "Wi-Fi controller unavailable")
            }
            if (running.get()) sleep(backoffMs)
            backoffMs = (backoffMs * 2).coerceAtMost(5_000)
        }
    }

    private fun sleep(milliseconds: Long) {
        try {
            Thread.sleep(milliseconds)
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
        }
    }
}
