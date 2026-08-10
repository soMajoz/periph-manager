package com.periphmanager.android.transport

import com.hoho.android.usbserial.driver.UsbSerialPort
import java.io.Closeable

/** Byte-stream transport shared by direct CH343 and authenticated Wi-Fi. */
interface Pm1Duplex : Closeable {
    val label: String
    fun read(buffer: ByteArray, timeoutMs: Int): Int
    fun write(bytes: ByteArray, timeoutMs: Int)
}

class UsbPm1Duplex(private val port: UsbSerialPort) : Pm1Duplex {
    override val label: String = "USB / CH343"

    override fun read(buffer: ByteArray, timeoutMs: Int): Int =
        port.read(buffer, timeoutMs)

    override fun write(bytes: ByteArray, timeoutMs: Int) {
        port.write(bytes, timeoutMs)
    }

    override fun close() = port.close()
}
