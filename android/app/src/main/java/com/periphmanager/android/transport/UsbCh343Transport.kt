package com.periphmanager.android.transport

import android.annotation.SuppressLint
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbManager
import android.os.Build
import android.util.Log
import com.hoho.android.usbserial.driver.Ch34xSerialDriver
import com.hoho.android.usbserial.driver.UsbSerialDriver
import com.hoho.android.usbserial.driver.UsbSerialProber
import com.hoho.android.usbserial.driver.UsbSerialPort
import java.io.IOException

/** USB Host transport for the WCH CH343 board used by the ESP32 controller. */
class UsbCh343Transport(
    private val context: Context,
    private val listener: Listener,
) {
    interface Listener {
        fun onPermissionRequired(device: UsbDevice)
        fun onConnected(client: Pm1Client, device: UsbDevice)
        fun onDisconnected(message: String)
        fun onTransportError(message: String)
    }

    private val usbManager = context.getSystemService(Context.USB_SERVICE) as UsbManager
    private val permissionAction = "${context.packageName}.USB_PERMISSION"
    private var currentClient: Pm1Client? = null
    private var receiverRegistered = false

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(receiverContext: Context, intent: Intent) {
            when (intent.action) {
                permissionAction -> {
                    val device = intent.usbDevice() ?: return
                    if (intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)) {
                        open(device)
                    } else {
                        listener.onDisconnected("USB permission was denied")
                    }
                }
                UsbManager.ACTION_USB_DEVICE_ATTACHED -> discover()
                UsbManager.ACTION_USB_DEVICE_DETACHED -> {
                    val device = intent.usbDevice()
                    if (device != null && isCh343(device)) close("CH343 disconnected")
                }
            }
        }
    }

    @SuppressLint("UnspecifiedRegisterReceiverFlag")
    fun start() {
        if (!receiverRegistered) {
            val filter = IntentFilter().apply {
                addAction(permissionAction)
                addAction(UsbManager.ACTION_USB_DEVICE_ATTACHED)
                addAction(UsbManager.ACTION_USB_DEVICE_DETACHED)
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                context.registerReceiver(receiver, filter, Context.RECEIVER_NOT_EXPORTED)
            } else {
                @Suppress("DEPRECATION")
                context.registerReceiver(receiver, filter)
            }
            receiverRegistered = true
        }
        discover()
    }

    fun stop() {
        close("USB session closed")
        if (receiverRegistered) {
            context.unregisterReceiver(receiver)
            receiverRegistered = false
        }
    }

    fun discover() {
        val device = usbManager.deviceList.values.firstOrNull(::isCh343)
        if (device == null) {
            Log.i(TAG, "CH343 not present")
            close("Connect the ESP32 CH343 cable")
        } else if (usbManager.hasPermission(device)) {
            Log.i(TAG, "CH343 present: ${device.deviceName}, permission granted")
            if (currentClient == null) open(device)
        } else {
            Log.i(TAG, "CH343 present: permission required")
            listener.onPermissionRequired(device)
        }
    }

    fun requestPermission(device: UsbDevice) {
        val flags = PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE
        val pendingIntent = PendingIntent.getBroadcast(
            context,
            0,
            Intent(permissionAction).setPackage(context.packageName),
            flags,
        )
        usbManager.requestPermission(device, pendingIntent)
    }

    private fun open(device: UsbDevice) {
        close("Reopening CH343")
        try {
            // The tested CH343 enumerates as CDC ACM (class 0x02). Prefer the
            // class driver; forcing the CH34x vendor driver makes this device
            // fail its init handshake with "Expected 0x0 byte, got 0x8".
            // Keep the explicit CH34x mapping as a fallback for vendor-specific
            // board revisions that do not expose CDC descriptors.
            val driver: UsbSerialDriver = UsbSerialProber.getDefaultProber().probeDevice(device)
                ?: run {
                    val table = UsbSerialProber.getDefaultProbeTable()
                    table.addProduct(CH343_VID, CH343_PID, Ch34xSerialDriver::class.java)
                    UsbSerialProber(table).probeDevice(device)
                }
                ?: throw IOException("No CDC/CH34x serial driver for ${device.deviceName}")
            val connection = usbManager.openDevice(device)
                ?: throw IOException("Android could not open ${device.deviceName}")
            val port = driver.ports.firstOrNull() ?: throw IOException("CH343 has no serial port")
            try {
                port.open(connection)
                port.setParameters(115200, 8, 1, UsbSerialPort.PARITY_NONE)
            } catch (error: Exception) {
                runCatching { port.close() }
                connection.close()
                throw error
            }
            val client = Pm1Client(port)
            currentClient = client
            Log.i(TAG, "CH343 serial port opened by ${driver.javaClass.simpleName} at 115200 8-N-1")
            listener.onConnected(client, device)
        } catch (error: Exception) {
            Log.e(TAG, "Unable to open CH343", error)
            listener.onTransportError(error.message ?: "Unable to open CH343")
        }
    }

    private fun close(message: String) {
        val hadClient = currentClient != null
        currentClient?.close()
        currentClient = null
        if (hadClient) listener.onDisconnected(message)
    }

    companion object {
        private const val TAG = "Pm1UsbTransport"
        const val CH343_VID = 0x1A86
        const val CH343_PID = 0x55D3

        fun isCh343(device: UsbDevice): Boolean =
            device.vendorId == CH343_VID && device.productId == CH343_PID

        @Suppress("DEPRECATION")
        private fun Intent.usbDevice(): UsbDevice? =
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                getParcelableExtra(UsbManager.EXTRA_DEVICE, UsbDevice::class.java)
            } else {
                getParcelableExtra(UsbManager.EXTRA_DEVICE)
            }
    }
}
