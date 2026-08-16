package com.periphmanager.android.transport

import android.annotation.SuppressLint
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothProfile
import android.bluetooth.BluetoothStatusCodes
import android.content.Context
import android.os.Build
import android.os.Handler
import android.os.Looper
import java.io.IOException
import java.util.UUID
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean

@SuppressLint("MissingPermission")
class AndroidBleGattSession private constructor(
    private val context: Context,
    val device: BluetoothDevice,
    private val listener: Listener,
) : BluetoothGattCallback(), BleGattSession {
    interface Listener {
        fun onReady(session: AndroidBleGattSession, duplex: Pm1Duplex)
        fun onDisconnected(session: AndroidBleGattSession, message: String)
        fun onError(session: AndroidBleGattSession, message: String)
    }

    private val setup = BleGattSetupState()
    private val handler = Handler(Looper.getMainLooper())
    private val incoming = BleStreamBuffer()
    private val closed = AtomicBoolean(false)
    private val readyDelivered = AtomicBoolean(false)
    private val writeGuard = Any()
    private val pendingGuard = Any()

    // 133 = GATT_ERROR: Android returns this transiently during BLE parameter
    // renegotiation (e.g. right after requestConnectionPriority). Retry a few
    // times with a short backoff before declaring the session broken.
    private val GATT_ERROR_TRANSIENT = 133
    private val MAX_WRITE_RETRIES = 3
    private val WRITE_RETRY_DELAY_MS = 120L

    @Volatile private var gatt: BluetoothGatt? = null
    @Volatile private var rxCharacteristic: BluetoothGattCharacteristic? = null
    @Volatile private var txCharacteristic: BluetoothGattCharacteristic? = null
    @Volatile private var pendingWrite: CountDownLatch? = null
    @Volatile private var pendingWriteStatus = BluetoothGatt.GATT_FAILURE

    private val setupTimeout = Runnable {
        val activeGatt = gatt ?: return@Runnable
        perform(activeGatt, setup.onSetupTimeout())
    }

    override val mtu: Int get() = setup.mtu

    fun open() {
        if (closed.get()) return
        // BlePm1Transport checks BLUETOOTH_CONNECT before constructing this
        // session; every call still catches SecurityException for revocation.
        gatt = device.connectGatt(context, false, this, BluetoothDevice.TRANSPORT_LE)
        if (gatt == null) fail("Android could not create a BLE GATT session")
        else handler.postDelayed(setupTimeout, SETUP_TIMEOUT_MS)
    }

    override fun onConnectionStateChange(activeGatt: BluetoothGatt, status: Int, newState: Int) {
        if (closed.get()) return
        if (status != BluetoothGatt.GATT_SUCCESS) {
            fail("BLE connection failed ($status)")
            return
        }
        when (newState) {
            BluetoothProfile.STATE_CONNECTED -> {
                handler.postDelayed({
                    perform(activeGatt, setup.onConnected())
                }, 500)
            }
            BluetoothProfile.STATE_DISCONNECTED -> disconnectFromRemote("BLE controller disconnected")
        }
    }

    override fun onMtuChanged(activeGatt: BluetoothGatt, negotiatedMtu: Int, status: Int) {
        if (closed.get()) return
        perform(
            activeGatt,
            setup.onMtuResolved(status == BluetoothGatt.GATT_SUCCESS, negotiatedMtu),
        )
    }

    override fun onServicesDiscovered(activeGatt: BluetoothGatt, status: Int) {
        if (closed.get()) return
        val service = if (status == BluetoothGatt.GATT_SUCCESS) activeGatt.getService(BleIds.SERVICE) else null
        val rx = service?.getCharacteristic(BleIds.RX)
        val tx = service?.getCharacteristic(BleIds.TX)
        val cccd = tx?.getDescriptor(CCCD)
        rxCharacteristic = rx
        txCharacteristic = tx
        perform(
            activeGatt,
            setup.onServicesDiscovered(
                service = service != null,
                rx = rx != null,
                tx = tx != null,
                cccd = cccd != null,
            ),
        )
    }

    override fun onDescriptorWrite(activeGatt: BluetoothGatt, descriptor: BluetoothGattDescriptor, status: Int) {
        if (closed.get() || descriptor.uuid != CCCD) return
        perform(
            activeGatt,
            setup.onNotificationDescriptorWritten(status == BluetoothGatt.GATT_SUCCESS),
        )
    }

    @Deprecated("Android callback retained for API 23-32")
    @Suppress("DEPRECATION")
    override fun onCharacteristicChanged(activeGatt: BluetoothGatt, characteristic: BluetoothGattCharacteristic) {
        acceptNotification(characteristic.uuid, characteristic.value ?: ByteArray(0))
    }

    override fun onCharacteristicChanged(
        activeGatt: BluetoothGatt,
        characteristic: BluetoothGattCharacteristic,
        value: ByteArray,
    ) {
        acceptNotification(characteristic.uuid, value)
    }

    override fun onCharacteristicWrite(
        activeGatt: BluetoothGatt,
        characteristic: BluetoothGattCharacteristic,
        status: Int,
    ) {
        if (characteristic.uuid != BleIds.RX) return
        synchronized(pendingGuard) {
            pendingWriteStatus = status
            pendingWrite?.countDown()
        }
    }

    @Throws(IOException::class)
    override fun writeAll(chunks: List<ByteArray>, timeoutMs: Int) {
        require(timeoutMs > 0)
        if (chunks.isEmpty()) return
        try {
            synchronized(writeGuard) {
                if (closed.get()) throw IOException("BLE controller connection is closed")
                val deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(timeoutMs.toLong())
                for (chunk in chunks) {
                    val remaining = deadline - System.nanoTime()
                    if (remaining <= 0) throw IOException("BLE write timed out")
                    writeChunk(chunk, remaining)
                }
            }
        } catch (error: IOException) {
            fail(error.message ?: "BLE write failed")
            throw error
        }
    }

    @Throws(IOException::class)
    private fun writeChunk(bytes: ByteArray, remainingNanos: Long) {
        var attempt = 0
        while (true) {
            val remainingAtAttempt = remainingNanos -
                attempt * TimeUnit.MILLISECONDS.toNanos(WRITE_RETRY_DELAY_MS)
            if (remainingAtAttempt <= 0) throw IOException("BLE write timed out")
            val status = writeChunkOnce(bytes, remainingAtAttempt)
            if (status == BluetoothGatt.GATT_SUCCESS) return
            if (status == GATT_ERROR_TRANSIENT && attempt < MAX_WRITE_RETRIES && !closed.get()) {
                ++attempt
                try {
                    Thread.sleep(WRITE_RETRY_DELAY_MS)
                } catch (_: InterruptedException) {
                    Thread.currentThread().interrupt()
                    throw IOException("BLE write interrupted")
                }
                continue
            }
            throw IOException("BLE write failed ($status)")
        }
    }

    /** Single write attempt; returns the GATT status code (0 = success). */
    @Throws(IOException::class)
    private fun writeChunkOnce(bytes: ByteArray, remainingNanos: Long): Int {
        val activeGatt = gatt ?: throw IOException("BLE GATT is unavailable")
        val characteristic = rxCharacteristic ?: throw IOException("BLE RX characteristic is unavailable")
        val completion = CountDownLatch(1)
        synchronized(pendingGuard) {
            if (pendingWrite != null) throw IOException("BLE write already in progress")
            pendingWriteStatus = BluetoothGatt.GATT_FAILURE
            pendingWrite = completion
        }
        val accepted = try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                activeGatt.writeCharacteristic(
                    characteristic,
                    bytes,
                    BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT,
                ) == BluetoothStatusCodes.SUCCESS
            } else {
                @Suppress("DEPRECATION")
                characteristic.value = bytes
                characteristic.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                @Suppress("DEPRECATION")
                activeGatt.writeCharacteristic(characteristic)
            }
        } catch (error: SecurityException) {
            clearPendingWrite(completion)
            throw IOException("Bluetooth permission was revoked", error)
        }
        if (!accepted) {
            clearPendingWrite(completion)
            throw IOException("Android rejected the BLE write")
        }
        try {
            if (!completion.await(remainingNanos, TimeUnit.NANOSECONDS)) {
                throw IOException("BLE write timed out")
            }
            if (closed.get()) throw IOException("BLE controller connection is closed")
            return pendingWriteStatus
        } catch (_: InterruptedException) {
            Thread.currentThread().interrupt()
            throw IOException("BLE write interrupted")
        } finally {
            clearPendingWrite(completion)
        }
    }

    private fun clearPendingWrite(expected: CountDownLatch) {
        synchronized(pendingGuard) {
            if (pendingWrite === expected) pendingWrite = null
        }
    }

    private fun acceptNotification(uuid: UUID, value: ByteArray) {
        if (closed.get() || uuid != BleIds.TX || value.isEmpty()) return
        if (!incoming.offer(value)) fail("BLE receive buffer overflow")
    }

    private fun perform(activeGatt: BluetoothGatt, action: BleGattSetupAction) {
        if (closed.get()) return
        try {
            when (action) {
                is BleGattSetupAction.RequestMtu -> {
                    if (!activeGatt.requestMtu(action.mtu)) {
                        perform(activeGatt, setup.onMtuResolved(success = false, negotiatedMtu = 0))
                    }
                }
                BleGattSetupAction.DiscoverServices -> {
                    if (!activeGatt.discoverServices()) fail("Android rejected BLE service discovery")
                }
                BleGattSetupAction.EnableNotifications -> enableNotifications(activeGatt)
                BleGattSetupAction.Ready -> {
                    if (readyDelivered.compareAndSet(false, true)) {
                        handler.removeCallbacks(setupTimeout)
                        // Request high priority first, then wait for the L2CAP
                        // Connection Parameter Update to settle before delivering
                        // the ready event. Writes sent during the update window
                        // fail with status 133 (GATT_ERROR) on many Android stacks.
                        runCatching {
                            activeGatt.requestConnectionPriority(BluetoothGatt.CONNECTION_PRIORITY_HIGH)
                        }
                        handler.postDelayed({
                            listener.onReady(this, BlePm1Duplex(this, incoming))
                        }, 800)
                    }
                }
                is BleGattSetupAction.Fail -> fail(action.message)
                BleGattSetupAction.Closed,
                BleGattSetupAction.Ignore -> Unit
            }
        } catch (error: SecurityException) {
            fail("Bluetooth permission was revoked: ${error.message.orEmpty()}")
        }
    }

    private fun enableNotifications(activeGatt: BluetoothGatt) {
        val tx = txCharacteristic ?: return fail("BLE TX characteristic is unavailable")
        val cccd = tx.getDescriptor(CCCD) ?: return fail("BLE notification descriptor is unavailable")
        if (!activeGatt.setCharacteristicNotification(tx, true)) {
            fail("Android rejected BLE notifications")
            return
        }
        val accepted = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            activeGatt.writeDescriptor(cccd, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE) ==
                BluetoothStatusCodes.SUCCESS
        } else {
            @Suppress("DEPRECATION")
            cccd.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
            @Suppress("DEPRECATION")
            activeGatt.writeDescriptor(cccd)
        }
        if (!accepted) fail("Android rejected the BLE notification descriptor")
    }

    private fun fail(message: String) {
        if (closed.compareAndSet(false, true)) {
            releaseGatt()
            listener.onError(this, message)
        }
    }

    private fun disconnectFromRemote(message: String) {
        if (closed.compareAndSet(false, true)) {
            setup.onDisconnected()
            releaseGatt(disconnect = false)
            listener.onDisconnected(this, message)
        }
    }

    override fun close() {
        if (!closed.compareAndSet(false, true)) return
        setup.onDisconnected()
        releaseGatt()
    }

    private fun releaseGatt(disconnect: Boolean = true) {
        handler.removeCallbacks(setupTimeout)
        incoming.close()
        synchronized(pendingGuard) { pendingWrite?.countDown() }
        val activeGatt = gatt
        gatt = null
        if (activeGatt != null) {
            if (disconnect) runCatching { activeGatt.disconnect() }
            runCatching { activeGatt.close() }
        }
    }

    companion object {
        private const val SETUP_TIMEOUT_MS = 25_000L
        private val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

        fun connect(
            context: Context,
            device: BluetoothDevice,
            listener: Listener,
        ): AndroidBleGattSession = AndroidBleGattSession(context.applicationContext, device, listener).also {
            it.open()
        }
    }
}
