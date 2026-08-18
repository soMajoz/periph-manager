package com.periphmanager.android

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.hardware.usb.UsbDevice
import android.net.Uri
import android.os.Bundle
import android.content.pm.PackageManager
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import android.text.InputType
import android.view.ViewGroup
import android.widget.EditText
import android.widget.ScrollView
import android.widget.Toast
import com.periphmanager.android.state.DeviceRepository
import com.periphmanager.android.state.CalibrationStore
import com.periphmanager.android.transport.Pm1Client
import com.periphmanager.android.transport.BlePm1Transport
import com.periphmanager.android.transport.BleUiState
import com.periphmanager.android.transport.ProfileFirmwareParser
import com.periphmanager.android.transport.SessionConsole
import com.periphmanager.android.transport.UsbCh343Transport
import com.periphmanager.android.ui.DashboardView
import com.periphmanager.android.ui.GamepadBinderExternalAction
import java.io.IOException
import java.util.Locale

class MainActivity : Activity(), UsbCh343Transport.Listener, BlePm1Transport.Listener {
    private lateinit var dashboard: DashboardView
    private lateinit var repository: DeviceRepository
    private lateinit var usbTransport: UsbCh343Transport
    private lateinit var connectionStore: BleConnectionStore
    private lateinit var bleTransport: BlePm1Transport
    private lateinit var sessionConsole: SessionConsole
    private lateinit var calibrationStore: CalibrationStore

    private var pendingFirmware: ByteArray? = null
    private var pendingDocumentBytes: ByteArray? = null
    private var blePermissionRequestPending = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.navigationBarColor = 0xFF070B13.toInt()
        window.statusBarColor = 0xFF070B13.toInt()
        window.decorView.setBackgroundColor(0xFF070B13.toInt())
        
        connectionStore = BleConnectionStore(this)
        calibrationStore = CalibrationStore(this)
        dashboard = DashboardView(this, calibrationStore)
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
        }, calibrationStore)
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
            is DashboardView.Action.ChooseParam -> chooseValue(action)
            is DashboardView.Action.ToggleProfileParam -> repository.toggleProfileParameter(action.profileId, action.field)
            is DashboardView.Action.AdjustCalibration -> repository.setRecoilCalibration(
                action.profileId,
                action.sight,
                action.muzzle,
                calibrationStore.adjust(action.profileId, action.sight, action.muzzle, action.delta),
            )
            is DashboardView.Action.ResetCalibration -> repository.setRecoilCalibration(
                action.profileId,
                action.sight,
                action.muzzle,
                calibrationStore.reset(action.profileId, action.sight, action.muzzle),
            )
            DashboardView.Action.ExportCalibration -> createDocument(
                calibrationStore.exportJson().toByteArray(Charsets.UTF_8),
                "application/json",
                "rust-recoil-calibration.json",
            )
            is DashboardView.Action.Tab -> Unit
            is DashboardView.Action.Connection -> selectConnectionMode(action.mode)
            is DashboardView.Action.Context -> repository.selectContext(action.context)
            is DashboardView.Action.InputMode -> repository.selectInputMode(action.mode)
            DashboardView.Action.PairBle -> bleTransport.pair()
            DashboardView.Action.ForgetBleOwner -> confirmBleOwnerReset()
            DashboardView.Action.ClearConsole -> sessionConsole.clear()
            is DashboardView.Action.ConsoleFilter -> Unit
            DashboardView.Action.ImportFirmware -> openFile(REQUEST_IMPORT_FIRMWARE, "application/octet-stream")
            DashboardView.Action.UploadFirmware -> {
                val bytes = pendingFirmware
                if (bytes == null) toast("Import and validate a .pmfw file first")
                else repository.uploadFirmware(bytes) { message -> runOnUiThread { toast(message, message != "Profile firmware uploaded") } }
            }
            DashboardView.Action.DownloadFirmware -> repository.downloadFirmware { bytes ->
                runOnUiThread {
                    if (bytes == null) toast("No profile firmware stored on ESP32", true)
                    else createDocument(bytes, "application/octet-stream", "profiles.pmfw")
                }
            }
            DashboardView.Action.ExportArchive -> repository.downloadArchive { bytes ->
                runOnUiThread {
                    if (bytes == null) toast("No device archive stored on ESP32", true)
                    else createDocument(bytes, "application/json", "device-archive.json")
                }
            }
            DashboardView.Action.ImportArchive -> openFile(REQUEST_IMPORT_ARCHIVE, "application/octet-stream")
            DashboardView.Action.CreatePreset -> promptPresetName()
            is DashboardView.Action.ApplyPreset -> repository.applyPreset(action.name)
            is DashboardView.Action.RenamePreset -> promptPresetRename(action.name)
            is DashboardView.Action.DeletePreset -> confirmPresetDelete(action.name)
            DashboardView.Action.ImportMethodFiles -> openMethodFiles()
            DashboardView.Action.ImportMethodFolder -> openMethodFolder()
            is DashboardView.Action.ExportMethodPack -> repository.exportMethodPack(action.name) { bytes ->
                runOnUiThread {
                    if (bytes == null) toast("Unable to export method pack", true)
                    else createDocument(bytes, "application/json", "${safeDocumentName(action.name)}.json")
                }
            }
            is DashboardView.Action.DeleteMethodPack -> confirmMethodPackDelete(action.name)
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

    private fun chooseValue(action: DashboardView.Action.ChooseParam) {
        val selected = action.options.indexOf(action.current).coerceAtLeast(0)
        AlertDialog.Builder(this)
            .setTitle(action.title)
            .setSingleChoiceItems(action.options.toTypedArray(), selected) { dialog, which ->
                sendParameter(action.key, action.options[which])
                dialog.dismiss()
            }
            .setNegativeButton("CANCEL", null)
            .show()
    }

    private fun isBindingKey(key: String): Boolean =
        key.endsWith("_bind") || key == "crouch_bind" || key == "ads_bind" ||
            key == "cycle_bind" || key == "toggle_bind" ||
            key.matches(Regex("c1\\.f(1[2-9]|20)"))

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
            "c1.f21" -> 1.0..1000.0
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

    private fun promptPresetName() {
        val input = EditText(this).apply {
            hint = "Preset name"
            inputType = InputType.TYPE_CLASS_TEXT
            isSingleLine = true
        }
        AlertDialog.Builder(this)
            .setTitle("Save current settings")
            .setMessage("The preset will be stored in the ESP32 controller archive.")
            .setView(input)
            .setPositiveButton("SAVE") { _, _ ->
                val name = input.text.toString().trim()
                if (name.isEmpty()) toast("Preset name is required", true)
                else repository.saveCurrentPreset(name) { message ->
                    runOnUiThread { toast(message, message != "Preset saved on ESP32") }
                }
            }
            .setNegativeButton("CANCEL", null)
            .show()
    }

    private fun confirmPresetDelete(name: String) {
        AlertDialog.Builder(this)
            .setTitle("Delete $name?")
            .setMessage("This removes the preset from the ESP32 controller archive.")
            .setPositiveButton("DELETE") { _, _ ->
                repository.deletePreset(name) { message ->
                    runOnUiThread { toast(message, message != "Preset deleted from ESP32") }
                }
            }
            .setNegativeButton("CANCEL", null)
            .show()
    }

    private fun promptPresetRename(currentName: String) {
        val input = EditText(this).apply {
            setText(currentName)
            selectAll()
            inputType = InputType.TYPE_CLASS_TEXT
            isSingleLine = true
        }
        AlertDialog.Builder(this)
            .setTitle("Rename preset")
            .setView(input)
            .setPositiveButton("RENAME") { _, _ ->
                val newName = input.text.toString().trim()
                if (newName.isEmpty()) toast("Preset name is required", true)
                else repository.renamePreset(currentName, newName) { message ->
                    runOnUiThread { toast(message, message != "Preset renamed on ESP32") }
                }
            }
            .setNegativeButton("CANCEL", null)
            .show()
    }

    private fun confirmMethodPackDelete(name: String) {
        AlertDialog.Builder(this)
            .setTitle("Delete method pack $name?")
            .setMessage("The encrypted pack and all its methods will be removed from the ESP32 archive.")
            .setPositiveButton("DELETE") { _, _ ->
                repository.deleteMethodPack(name) { message ->
                    runOnUiThread { toast(message, message != "Deleted $name from ESP32") }
                }
            }
            .setNegativeButton("CANCEL", null)
            .show()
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

    private fun openFile(requestCode: Int, mime: String) {
        startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = mime
        }, requestCode)
    }

    private fun openMethodFiles() {
        startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
            putExtra(Intent.EXTRA_MIME_TYPES, arrayOf("application/json", "text/plain", "application/octet-stream"))
            putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true)
        }, REQUEST_IMPORT_METHOD_FILES)
    }

    private fun openMethodFolder() {
        startActivityForResult(
            Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).addFlags(
                Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION,
            ),
            REQUEST_IMPORT_METHOD_FOLDER,
        )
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
                REQUEST_IMPORT_FIRMWARE -> {
                    val bytes = readUri(requireNotNull(uri) { "No firmware file was selected" })
                    ProfileFirmwareParser.parse(bytes)
                    pendingFirmware = bytes
                    toast("PMFW validated; tap UPLOAD to send it to ESP32")
                }
                REQUEST_IMPORT_ARCHIVE -> repository.uploadArchive(readUri(requireNotNull(uri) { "No archive file was selected" })) { message ->
                    runOnUiThread { toast(message, message != "Device archive uploaded") }
                }
                REQUEST_IMPORT_METHOD_FILES -> importMethodUris(selectedUris(data))
                REQUEST_IMPORT_METHOD_FOLDER -> importMethodFolder(requireNotNull(uri) { "No method folder was selected" })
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

    private fun readUri(uri: Uri): ByteArray {
        val bytes = contentResolver.openInputStream(uri)?.use { it.readBytes() }
            ?: throw IOException("Cannot read selected file")
        if (bytes.size > 4 * 1024 * 1024) throw IOException("File is too large")
        return bytes
    }

    private fun selectedUris(data: Intent): List<Uri> {
        val result = linkedSetOf<Uri>()
        data.clipData?.let { clip ->
            for (index in 0 until clip.itemCount) result += clip.getItemAt(index).uri
        }
        data.data?.let(result::add)
        return result.toList()
    }

    private fun importMethodUris(uris: List<Uri>) {
        try {
            val files = uris.map { uri -> displayName(uri) to readUri(uri) }
                .filter { (name, _) -> supportedMethodFile(name) }
            require(files.isNotEmpty()) { "Select at least one .json or .amc file" }
            require(files.size <= 128) { "A maximum of 128 method files can be imported at once" }
            require(files.sumOf { it.second.size.toLong() } <= MAX_METHOD_IMPORT_BYTES) {
                "Selected method files are too large"
            }
            repository.importMethodPacks(files) { message ->
                runOnUiThread { toast(message, !message.startsWith("Imported ")) }
            }
        } catch (error: Exception) {
            toast(error.message ?: "Unable to read method files", true)
        }
    }

    private fun importMethodFolder(treeUri: Uri) {
        try {
            val treeId = DocumentsContract.getTreeDocumentId(treeUri)
            val children = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, treeId)
            val files = mutableListOf<Pair<String, ByteArray>>()
            val projection = arrayOf(
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE,
            )
            contentResolver.query(children, projection, null, null, null)?.use { cursor ->
                val idColumn = cursor.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_DOCUMENT_ID)
                val nameColumn = cursor.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_DISPLAY_NAME)
                val mimeColumn = cursor.getColumnIndexOrThrow(DocumentsContract.Document.COLUMN_MIME_TYPE)
                while (cursor.moveToNext()) {
                    if (cursor.getString(mimeColumn) == DocumentsContract.Document.MIME_TYPE_DIR) continue
                    val name = cursor.getString(nameColumn)
                    if (!supportedMethodFile(name)) continue
                    val childUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, cursor.getString(idColumn))
                    files += name to readUri(childUri)
                }
            }
            importMethodUrisFromBytes(files)
        } catch (error: Exception) {
            toast(error.message ?: "Unable to read method folder", true)
        }
    }

    private fun importMethodUrisFromBytes(files: List<Pair<String, ByteArray>>) {
        require(files.isNotEmpty()) { "No supported .json or .amc files found" }
        require(files.size <= 128) { "A maximum of 128 method files can be imported at once" }
        require(files.sumOf { it.second.size.toLong() } <= MAX_METHOD_IMPORT_BYTES) {
            "Selected method files are too large"
        }
        repository.importMethodPacks(files) { message ->
            runOnUiThread { toast(message, !message.startsWith("Imported ")) }
        }
    }

    private fun displayName(uri: Uri): String {
        contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
            if (cursor.moveToFirst()) return cursor.getString(0)
        }
        return uri.lastPathSegment?.substringAfterLast('/') ?: "method.json"
    }

    private fun supportedMethodFile(name: String): Boolean =
        name.substringAfterLast('.', "").lowercase(Locale.ROOT) in setOf("json", "amc")

    private fun safeDocumentName(name: String): String = name.map { char ->
        if (char.isLetterOrDigit() || char == '-' || char == '_') char else '_'
    }.joinToString("").ifEmpty { "method-pack" }

    private fun toast(message: String, error: Boolean = false) {
        Toast.makeText(this, message, if (error) Toast.LENGTH_LONG else Toast.LENGTH_SHORT).show()
    }

    private fun dp(value: Float): Float = value * resources.displayMetrics.density

    private companion object {
        const val REQUEST_IMPORT_FIRMWARE = 100
        const val REQUEST_IMPORT_ARCHIVE = 101
        const val REQUEST_CREATE_DOCUMENT = 102
        const val REQUEST_BLE_PERMISSIONS = 103
        const val REQUEST_IMPORT_METHOD_FILES = 104
        const val REQUEST_IMPORT_METHOD_FOLDER = 105
        const val MAX_METHOD_IMPORT_BYTES = 3_000_000L
    }
}
