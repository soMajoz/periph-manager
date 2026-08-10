package com.periphmanager.android.transport

import android.Manifest
import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothManager
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import com.periphmanager.android.BleConnectionStore

data class BleUiState(
    val status: String = "BLE is idle",
    val ownerSelected: Boolean = false,
    val connected: Boolean = false,
    val pairing: Boolean = false,
)

@SuppressLint("MissingPermission")
class BlePm1Transport(
    context: Context,
    private val store: BleConnectionStore,
    private val listener: Listener,
) {
    interface Listener {
        fun onBlePermissionRequired(permissions: Array<String>)
        fun onBleConnected(client: Pm1Client)
        fun onBleDisconnected(message: String)
        fun onBleStatus(state: BleUiState)
        fun onBleTransportError(message: String)
    }

    private val context = context.applicationContext
    private val handler = Handler(Looper.getMainLooper())
    private val bluetoothManager = context.getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager
    private val state = BleConnectionState()

    private var running = false
    private var receiverRegistered = false
    private var scanning = false
    private var pairingScan = false
    private var pendingBondAddress: String? = null
    private var currentSession: AndroidBleGattSession? = null
    private var activeClient: Pm1Client? = null
    private var selectedAddress: String? = null
    private var uiState = BleUiState()

    private val scanTimeout = Runnable {
        if (!running || !scanning) return@Runnable
        val wasPairing = pairingScan
        stopScan()
        if (wasPairing) {
            publish("Pairing window scan finished; hold BOOT for 2 seconds and try PAIR again", pairing = false)
        } else {
            execute(state.onDisconnected())
        }
    }

    private val retry = Runnable {
        if (running) execute(state.onRetryTimer())
    }

    private val scanCallback = object : ScanCallback() {
        override fun onScanResult(callbackType: Int, result: ScanResult) {
            handler.post {
                if (!running || !scanning) return@post
                val device = result.device ?: return@post
                val bonded = runCatching { device.bondState == BluetoothDevice.BOND_BONDED }
                    .getOrDefault(false)
                execute(
                    state.onScanMatch(
                        address = device.address,
                        isBonded = bonded,
                        serviceMatches = true,
                    ),
                )
            }
        }

        override fun onScanFailed(errorCode: Int) {
            handler.post {
                if (!running) return@post
                stopScan()
                listener.onBleTransportError("BLE scan failed ($errorCode)")
                execute(state.onDisconnected())
            }
        }
    }

    private val bondReceiver = object : BroadcastReceiver() {
        override fun onReceive(receiverContext: Context, intent: Intent) {
            if (intent.action == BluetoothAdapter.ACTION_STATE_CHANGED) {
                handler.post {
                    if (!running) return@post
                    when (intent.getIntExtra(BluetoothAdapter.EXTRA_STATE, BluetoothAdapter.ERROR)) {
                        BluetoothAdapter.STATE_ON -> execute(state.onPermissionResult(hasRequiredPermissions()))
                        BluetoothAdapter.STATE_OFF -> {
                            stopScan()
                            disconnectCurrent("Bluetooth is disabled")
                            publish("Enable Bluetooth on this phone", connected = false, pairing = false)
                        }
                    }
                }
                return
            }
            if (intent.action != BluetoothDevice.ACTION_BOND_STATE_CHANGED) return
            val device = intent.bluetoothDevice() ?: return
            handler.post {
                if (!running || !device.address.equals(pendingBondAddress, ignoreCase = true)) return@post
                when (device.bondState) {
                    BluetoothDevice.BOND_BONDED -> {
                        pendingBondAddress = null
                        execute(state.onBonded(device.address))
                    }
                    BluetoothDevice.BOND_NONE -> {
                        pendingBondAddress = null
                        publish("Android did not create the controller bond", pairing = false)
                    }
                }
            }
        }
    }

    fun start() {
        if (running) return
        running = true
        selectedAddress = store.ownerAddress()
        registerBondReceiver()
        val permission = hasRequiredPermissions()
        publish(
            if (store.ownerAddress() == null) "Hold controller BOOT for 2 seconds, then tap PAIR" else "Searching for bonded controller",
            ownerSelected = store.ownerAddress() != null,
        )
        execute(state.onForeground(permission, store.ownerAddress()))
    }

    fun stop(message: String = "BLE is paused while the app is in background") {
        if (!running) return
        running = false
        handler.removeCallbacks(scanTimeout)
        handler.removeCallbacks(retry)
        stopScan()
        execute(state.onBackground())
        unregisterBondReceiver()
        publish(message, connected = false, pairing = false)
    }

    fun pair() {
        if (!running) return
        publish("Scanning the 60-second physical pairing window", pairing = true)
        execute(state.onPairRequested(hasRequiredPermissions()))
    }

    fun onPermissionResult(granted: Boolean) {
        if (!running) return
        if (!granted) publish("Bluetooth permission was denied", pairing = false)
        execute(state.onPermissionResult(granted))
    }

    fun resetOwner() {
        val client = activeClient
        if (!running || client == null) {
            listener.onBleTransportError("Connect through BLE before forgetting the owner")
            return
        }
        Thread({
            val result = runCatching { client.resetBleOwner() }
            handler.post {
                result.onSuccess {
                    store.clearOwnerAddress()
                    selectedAddress = null
                    stop("BLE owner cleared by the controller")
                    start()
                }.onFailure { error ->
                    listener.onBleTransportError(error.message ?: "Unable to clear BLE owner")
                }
            }
        }, "pm1-ble-owner-reset").apply {
            isDaemon = true
            start()
        }
    }

    private fun execute(action: BleAction) {
        when (action) {
            BleAction.RequestPermissions -> listener.onBlePermissionRequired(requiredPermissions())
            is BleAction.StartScan -> startScan(action.pairing)
            is BleAction.CreateBond -> createBond(action.address)
            is BleAction.Connect -> connect(action.address)
            is BleAction.RetryAfter -> {
                handler.removeCallbacks(retry)
                handler.postDelayed(retry, action.delayMs)
                publish("BLE controller unavailable; retrying in ${action.delayMs} ms", connected = false)
            }
            BleAction.Disconnect -> disconnectCurrent("BLE session closed")
            BleAction.Ignore -> Unit
        }
    }

    private fun startScan(pairing: Boolean) {
        if (!running || !hasRequiredPermissions()) return
        val adapter = bluetoothManager.adapter
        if (adapter == null || !adapter.isEnabled) {
            publish("Enable Bluetooth on this phone", pairing = false)
            return
        }
        val scanner = adapter.bluetoothLeScanner
        if (scanner == null) {
            listener.onBleTransportError("Bluetooth LE scanner is unavailable")
            return
        }
        stopScan()
        pairingScan = pairing
        val filter = ScanFilter.Builder().setServiceUuid(ParcelUuid(BleIds.SERVICE)).build()
        val settings = ScanSettings.Builder()
            .setScanMode(ScanSettings.SCAN_MODE_BALANCED)
            .build()
        try {
            scanner.startScan(listOf(filter), settings, scanCallback)
            scanning = true
            handler.postDelayed(scanTimeout, if (pairing) PAIR_SCAN_MS else OWNER_SCAN_MS)
            publish(
                if (pairing) "Scanning the physical pairing window" else "Searching for bonded controller",
                pairing = pairing,
            )
        } catch (error: SecurityException) {
            listener.onBlePermissionRequired(requiredPermissions())
        }
    }

    private fun stopScan() {
        handler.removeCallbacks(scanTimeout)
        if (!scanning) return
        scanning = false
        runCatching { bluetoothManager.adapter?.bluetoothLeScanner?.stopScan(scanCallback) }
        pairingScan = false
    }

    private fun createBond(address: String) {
        stopScan()
        val device = remoteDevice(address) ?: return
        pendingBondAddress = address
        publish("Waiting for Android to create the secure bond", pairing = true)
        val accepted = runCatching { device.createBond() }.getOrDefault(false)
        if (!accepted) {
            pendingBondAddress = null
            publish("Android rejected the bond request", pairing = false)
        }
    }

    private fun connect(address: String) {
        if (!running || !hasRequiredPermissions()) return
        stopScan()
        disconnectCurrent(null)
        val device = remoteDevice(address) ?: return
        selectedAddress = address
        publish("Opening encrypted BLE controller session", ownerSelected = true, pairing = false)
        try {
            currentSession = AndroidBleGattSession.connect(context, device, object : AndroidBleGattSession.Listener {
                override fun onReady(session: AndroidBleGattSession, duplex: Pm1Duplex) {
                    handler.post { acceptReadySession(session, duplex, address) }
                }

                override fun onDisconnected(session: AndroidBleGattSession, message: String) {
                    handler.post { acceptTerminalSession(session, message, isError = false) }
                }

                override fun onError(session: AndroidBleGattSession, message: String) {
                    handler.post { acceptTerminalSession(session, message, isError = true) }
                }
            })
        } catch (error: SecurityException) {
            listener.onBlePermissionRequired(requiredPermissions())
        } catch (error: Exception) {
            listener.onBleTransportError(error.message ?: "Unable to open BLE controller")
            execute(state.onDisconnected())
        }
    }

    private fun acceptReadySession(session: AndroidBleGattSession, duplex: Pm1Duplex, address: String) {
        if (!running || currentSession !== session) {
            duplex.close()
            return
        }
        val client = Pm1Client(duplex)
        activeClient = client
        selectedAddress = address
        store.setOwnerAddress(address)
        state.onSessionReady()
        publish("Bonded BLE controller connected", ownerSelected = true, connected = true, pairing = false)
        listener.onBleConnected(client)
    }

    private fun acceptTerminalSession(session: AndroidBleGattSession, message: String, isError: Boolean) {
        if (currentSession !== session) return
        currentSession = null
        activeClient?.close()
        activeClient = null
        listener.onBleDisconnected(message)
        publish(message, connected = false, pairing = false)
        if (isError) listener.onBleTransportError(message)
        execute(state.onDisconnected())
    }

    private fun disconnectCurrent(message: String?) {
        val hadClient = activeClient != null || currentSession != null
        activeClient?.close()
        activeClient = null
        currentSession?.close()
        currentSession = null
        if (hadClient && message != null) listener.onBleDisconnected(message)
    }

    private fun remoteDevice(address: String): BluetoothDevice? = try {
        bluetoothManager.adapter?.getRemoteDevice(address)
    } catch (error: Exception) {
        listener.onBleTransportError(error.message ?: "Invalid BLE owner address")
        null
    }

    private fun publish(
        status: String,
        ownerSelected: Boolean = store.ownerAddress() != null || selectedAddress != null,
        connected: Boolean = activeClient != null,
        pairing: Boolean = uiState.pairing,
    ) {
        uiState = BleUiState(status, ownerSelected, connected, pairing)
        listener.onBleStatus(uiState)
    }

    private fun registerBondReceiver() {
        if (receiverRegistered) return
        val filter = IntentFilter().apply {
            addAction(BluetoothDevice.ACTION_BOND_STATE_CHANGED)
            addAction(BluetoothAdapter.ACTION_STATE_CHANGED)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            // Bluetooth broadcasts originate from the privileged Bluetooth app,
            // not from this process or the Android system UID. NOT_EXPORTED makes
            // Android 13+ silently reject BOND_STATE_CHANGED from that app.
            context.registerReceiver(bondReceiver, filter, receiverFlagsForSdk(Build.VERSION.SDK_INT))
        } else {
            @Suppress("DEPRECATION")
            context.registerReceiver(bondReceiver, filter)
        }
        receiverRegistered = true
    }

    private fun unregisterBondReceiver() {
        if (!receiverRegistered) return
        runCatching { context.unregisterReceiver(bondReceiver) }
        receiverRegistered = false
    }

    private fun hasRequiredPermissions(): Boolean = requiredPermissions().all {
        context.checkSelfPermission(it) == PackageManager.PERMISSION_GRANTED
    }

    private fun requiredPermissions(): Array<String> = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
        arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
    } else {
        arrayOf(Manifest.permission.ACCESS_COARSE_LOCATION, Manifest.permission.ACCESS_FINE_LOCATION)
    }

    @Suppress("DEPRECATION")
    private fun Intent.bluetoothDevice(): BluetoothDevice? =
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            getParcelableExtra(BluetoothDevice.EXTRA_DEVICE, BluetoothDevice::class.java)
        } else {
            getParcelableExtra(BluetoothDevice.EXTRA_DEVICE)
        }

    companion object {
        private const val OWNER_SCAN_MS = 10_000L
        private const val PAIR_SCAN_MS = 60_000L

        internal fun receiverFlagsForSdk(sdk: Int): Int =
            if (sdk >= Build.VERSION_CODES.TIRAMISU) Context.RECEIVER_EXPORTED else 0
    }
}
