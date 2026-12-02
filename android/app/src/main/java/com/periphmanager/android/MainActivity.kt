package com.periphmanager.android

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.hardware.usb.UsbDevice
import android.net.Uri
import android.os.Bundle
import android.content.pm.PackageManager
import android.text.InputType
import android.view.ViewGroup
import android.widget.EditText
import android.widget.ScrollView
import android.widget.Toast
import com.periphmanager.android.state.DeviceRepository
import com.periphmanager.android.transport.Pm1Client
import com.periphmanager.android.transport.BlePm1Transport
import com.periphmanager.android.transport.BleUiState
import com.periphmanager.android.transport.SessionConsole
import com.periphmanager.android.transport.UsbCh343Transport
import com.periphmanager.android.ui.DashboardView
import com.periphmanager.android.ui.GamepadBinderExternalAction
import java.util.Locale

class MainActivity : Activity(), UsbCh343Transport.Listener, BlePm1Transport.Listener {
    private lateinit var dashboard: DashboardView
    private lateinit var repository: DeviceRepository
    private lateinit var usbTransport: UsbCh343Transport
    private lateinit var connectionStore: BleConnectionStore
    private lateinit var bleTransport: BlePm1Transport
    private lateinit var sessionConsole: SessionConsole
    private var pendingDocumentBytes: ByteArray? = null
    private var blePermissionRequestPending = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.navigationBarColor = 0xFF070B13.toInt()
        window.statusBarColor = 0xFF070B13.toInt()
        window.decorView.setBackgroundColor(0xFF070B13.toInt())
        
        connectionStore = BleConnectionStore(this)
        dashboard = DashboardView(this)
        dashboard.setConnectionMode(connectionStore.mode())
        dashboard.onAction = { action -> handleAction(action) }
        val scroll = ScrollView(this).apply {
            isFillViewport = true
            clipToPadding = false
            setBackgroundColor(0xFF070B13.toInt())
            setPadding(0, 0, 0, dp(48f).toInt())
            addView(dashboard, ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        }
        setContentView(scroll)
        sessionConsole = SessionConsole().also { log ->
            log.onChanged = { entries -> runOnUiThread { dashboard.setConsoleEntries(entries) } }
        }
        repository = DeviceRepository(sessionConsole, { snapshot ->
            runOnUiThread { dashboard.render(snapshot) }
        })
        usbTransport = UsbCh343Transport(this, this)
        bleTransport = BlePm1Transport(this, connectionStore, this)
        
        val intent = android.content.Intent(this, TransportService::class.java)
        if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.O) {
            startForegroundService(intent)
        } else {
            startService(intent)
        }
    }

    override fun onStart() {
        super.onStart()
        startSelectedTransport()
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        // USB_DEVICE_ATTACHED must reuse this Activity. Starting a second
        // transport instance closes the first CH343 connection while its PM1
        // subscription is still waiting for a reply.
        if (connectionStore.mode() == BleConnectionMode.USB) usbTransport.discover()
    }

    override fun onStop() {
        super.onStop()
    }

    override fun onDestroy() {
        usbTransport.stop()
        bleTransport.stop()
        repository.close()
        super.onDestroy()
    }

    override fun onPermissionRequired(device: UsbDevice) = usbTransport.requestPermission(device)

    override fun onConnected(client: Pm1Client, device: UsbDevice) = repository.attach(client)

    override fun onDisconnected(message: String) = repository.detach(message)

    override fun onBleConnected(client: Pm1Client) = repository.attach(client)

    override fun onBleDisconnected(message: String) = repository.detach(message)

    override fun onBlePermissionRequired(permissions: Array<String>) {
        if (blePermissionRequestPending || permissions.isEmpty()) return
        blePermissionRequestPending = true
        requestPermissions(permissions, REQUEST_BLE_PERMISSIONS)
    }

    override fun onBleStatus(state: BleUiState) =
        runOnUiThread { dashboard.setBleState(state) }

    override fun onBleTransportError(message: String) =
        runOnUiThread { toast(message, true) }

    override fun onTransportError(message: String) =
        runOnUiThread { toast(message, true) }

    private fun handleAction(action: DashboardView.Action) {

        when (action) {
            DashboardView.Action.Refresh -> repository.refresh()
            DashboardView.Action.ToggleMacro -> repository.toggleMacro()
            is DashboardView.Action.Adjust -> nudge(action.key, action.amount)
            is DashboardView.Action.SetParam -> if (isBindingKey(action.key)) {
                chooseBinding(action.title, action.key)
            } else editValue(action.title, action.current) { value ->
                sendParameter(action.key, value)
            }
            is DashboardView.Action.SetBooleanParam -> sendParameter(action.key, if (action.value) "1" else "0")
            is DashboardView.Action.ToggleParam -> repository.toggleParameter(action.key)
            is DashboardView.Action.SelectProfile -> repository.selectProfile(action.profileId)
            is DashboardView.Action.RenameProfile -> promptProfileRename(action.profileId, action.currentName)
            is DashboardView.Action.MoveProfile -> repository.moveProfile(action.profileId, action.delta)
            is DashboardView.Action.ChooseProfileParam -> chooseProfileValue(action)
            is DashboardView.Action.ToggleProfileParam -> repository.toggleProfileParameter(action.profileId, action.field)
            is DashboardView.Action.Tab -> Unit
            is DashboardView.Action.Connection -> selectConnectionMode(action.mode)
            is DashboardView.Action.Context -> repository.selectContext(action.context)
            is DashboardView.Action.InputMode -> repository.selectInputMode(action.mode)
            DashboardView.Action.PairBle -> bleTransport.pair()
            DashboardView.Action.ForgetBleOwner -> confirmBleOwnerReset()
            DashboardView.Action.ClearConsole -> sessionConsole.clear()
            DashboardView.Action.OpenGamepadBinder -> Unit
            DashboardView.Action.OpenPatternViewer,
            DashboardView.Action.ClosePatternViewer,
            DashboardView.Action.TogglePatternViewer,
            DashboardView.Action.ReseedPatternViewer -> Unit
            is DashboardView.Action.Gamepad -> handleGamepadAction(action.action)
        }
    }

    private fun handleGamepadAction(action: GamepadBinderExternalAction) {
        when (action) {
            GamepadBinderExternalAction.Refresh -> repository.refreshGamepadMapping()
            is GamepadBinderExternalAction.BeginCapture -> {
                repository.beginGamepadCapture(action.target) { result ->
                    runOnUiThread { dashboard.acceptGamepadCapture(result) }
                }
            }
            GamepadBinderExternalAction.CancelCapture,
            GamepadBinderExternalAction.Close,
            -> repository.cancelGamepadCapture()
            is GamepadBinderExternalAction.Mutate -> {
                repository.mutateGamepadMapping(action.mutation) { result ->
                    runOnUiThread { dashboard.acceptGamepadMutation(result) }
                }
            }
        }
    }

    private fun chooseProfileValue(action: DashboardView.Action.ChooseProfileParam) {
        if (action.options.isEmpty()) {
            editValue(action.title, action.current) { value ->
                repository.setProfileParameter(action.profileId, action.field, value)
            }
            return
        }
        val selected = action.options.indexOf(action.current).coerceAtLeast(0)
        AlertDialog.Builder(this)
            .setTitle(action.title)
            .setSingleChoiceItems(action.options.toTypedArray(), selected) { dialog, which ->
                repository.setProfileParameter(action.profileId, action.field, action.options[which])
                dialog.dismiss()
            }
            .setNegativeButton("CANCEL", null)
            .show()
    }

    private fun promptProfileRename(profileId: String, currentName: String) {
        val input = EditText(this).apply {
            setText(currentName)
            selectAll()
            inputType = InputType.TYPE_CLASS_TEXT
            isSingleLine = true
        }
        AlertDialog.Builder(this)
            .setTitle("Profile name")
            .setMessage("The engine identifier remains $profileId; only its controller-owned label changes.")
            .setView(input)
            .setPositiveButton("SAVE") { _, _ -> repository.renameProfile(profileId, input.text.toString()) }
            .setNeutralButton("RESET") { _, _ -> repository.renameProfile(profileId, profileId) }
            .setNegativeButton("CANCEL", null)
            .show()
    }

    private fun isBindingKey(key: String): Boolean =
        key.endsWith("_bind") || key == "crouch_bind" || key == "ads_bind" ||
            key == "cycle_bind" || key == "toggle_bind" ||
            key == "c1.f14"

    private fun chooseBinding(title: String, key: String) {
        var completed = false
        val dialog = AlertDialog.Builder(this)
            .setTitle(title)
            .setMessage("Press a key or mouse button connected to the controller USB hub.")
            .setNeutralButton("CLEAR") { _, _ ->
                completed = true
                repository.cancelBindCapture()
                sendParameter(key, "Unbound")
            }
            .setNegativeButton("CANCEL") { _, _ ->
                completed = true
                repository.cancelBindCapture()
            }
            .create()
        dialog.setOnCancelListener {
            completed = true
            repository.cancelBindCapture()
        }
        dialog.show()
        repository.beginBindCapture { result ->
            runOnUiThread {
                if (completed) return@runOnUiThread
                result.onSuccess { label ->
                    completed = true
                    sendParameter(key, label)
                    dialog.dismiss()
                }.onFailure { error ->
                    completed = true
                    toast(error.message ?: "Unable to capture the physical key", true)
                    dialog.dismiss()
                }
            }
        }
    }

    private fun editValue(title: String, current: String, onValue: (String) -> Unit) {
        val numeric = current.toDoubleOrNull() != null
        val input = EditText(this).apply {
            setText(current.takeUnless { it == "—" || it == "Unbound" } ?: "")
            selectAll()
            inputType = if (numeric) {
                InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL or InputType.TYPE_NUMBER_FLAG_SIGNED
            } else InputType.TYPE_CLASS_TEXT
            isSingleLine = true
        }
        AlertDialog.Builder(this)
            .setTitle(title)
            .setView(input)
            .setPositiveButton("SAVE") { _, _ ->
                val value = input.text.toString().trim()
                if (value.isNotEmpty()) onValue(value)
            }
            .setNegativeButton("CANCEL", null)
            .show()
    }

    private fun sendParameter(key: String, raw: String) {
        val numericRange = when (key) {
            "sensitivity", "ads_sensitivity" -> 0.01..5.0
            "fov" -> 1.0..90.0
            "humanizer_strength" -> 0.1..2.0
            "hipfire_mult" -> 0.1..3.0
            "stp_crouch", "stp_stand" -> 0.0..100.0
            else -> if (key.endsWith("_burst_delay")) 0.5..10.0 else null
        }
        if (numericRange == null) {
            repository.setParameter(key, raw)
            return
        }
        val value = raw.replace(',', '.').toDoubleOrNull()
        if (value == null || !value.isFinite() || value !in numericRange) {
            toast("${key.replace('_', ' ')}: ${numericRange.start}–${numericRange.endInclusive}", true)
            return
        }
        repository.setParameter(key, String.format(Locale.US, "%.6f", value).trimEnd('0').trimEnd('.'))
    }

    private fun nudge(key: String, amount: Double) {
        val current = dashboard.numericValue(key) ?: return
        val next = (current + amount).coerceIn(
            if (key == "fov" || key.endsWith("_burst_delay")) {
                if (key.endsWith("_burst_delay")) 0.5 else 1.0
            } else 0.0,
            when (key) {
                "fov" -> 180.0
                "sensitivity", "ads_sensitivity" -> 5.0
                else -> if (key.endsWith("_burst_delay")) 10.0 else 100.0
            },
        )
        repository.setParameter(key, String.format(Locale.US, "%.2f", next).trimEnd('0').trimEnd('.'))
    }

    private fun startSelectedTransport() {
        when (connectionStore.mode()) {
            BleConnectionMode.USB -> usbTransport.start()
            BleConnectionMode.BLE -> bleTransport.start()
        }
    }

    private fun selectConnectionMode(mode: BleConnectionMode) {
        if (connectionStore.mode() == mode) return
        usbTransport.stop()
        bleTransport.stop()
        repository.detach("Switching controller transport")
        connectionStore.setMode(mode)
        dashboard.setConnectionMode(mode)
        startSelectedTransport()
    }

    private fun confirmBleOwnerReset() {
        AlertDialog.Builder(this)
            .setTitle("Forget BLE owner?")
            .setMessage("The connected controller will clear its BLE owner and bond, then return to pairing mode.")
            .setPositiveButton("FORGET") { _, _ -> bleTransport.resetOwner() }
            .setNegativeButton("CANCEL", null)
            .show()
    }

    override fun onRequestPermissionsResult(
        requestCode: Int,
        permissions: Array<out String>,
        grantResults: IntArray,
    ) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode != REQUEST_BLE_PERMISSIONS) return
        blePermissionRequestPending = false
        val granted = grantResults.isNotEmpty() && grantResults.all { it == PackageManager.PERMISSION_GRANTED }
        bleTransport.onPermissionResult(granted)
    }

    private fun createDocument(bytes: ByteArray, mime: String, name: String) {
        pendingDocumentBytes = bytes
        startActivityForResult(
            Intent(Intent.ACTION_CREATE_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE)
                type = mime
                putExtra(Intent.EXTRA_TITLE, name)
            },
            REQUEST_CREATE_DOCUMENT,
        )
    }

    @Deprecated("Deprecated in Android API Activity; retained for API 23 compatibility")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (resultCode != RESULT_OK || data == null) return
        val uri = data.data
        try {
            when (requestCode) {
                REQUEST_CREATE_DOCUMENT -> {
                    val bytes = pendingDocumentBytes ?: return
                    contentResolver.openOutputStream(requireNotNull(uri) { "No export location was selected" })?.use { it.write(bytes) }
                    pendingDocumentBytes = null
                    toast("Export saved")
                }
            }
        } catch (error: Exception) {
            toast(error.message ?: "File operation failed", true)
        }
    }

    private fun toast(message: String, error: Boolean = false) {
        Toast.makeText(this, message, if (error) Toast.LENGTH_LONG else Toast.LENGTH_SHORT).show()
    }

    private fun dp(value: Float): Float = value * resources.displayMetrics.density

    private companion object {
        const val REQUEST_CREATE_DOCUMENT = 102
        const val REQUEST_BLE_PERMISSIONS = 103
    }
}
