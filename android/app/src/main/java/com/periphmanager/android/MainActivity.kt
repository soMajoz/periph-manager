package com.periphmanager.android

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.hardware.usb.UsbDevice
import android.net.Uri
import android.os.Bundle
import android.text.InputType
import android.text.Editable
import android.text.TextWatcher
import android.view.ViewGroup
import android.widget.ArrayAdapter
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ListView
import android.widget.ScrollView
import android.widget.Toast
import com.periphmanager.android.state.DeviceRepository
import com.periphmanager.android.transport.Pm1Client
import com.periphmanager.android.transport.ProfileFirmwareParser
import com.periphmanager.android.transport.UsbCh343Transport
import com.periphmanager.android.ui.DashboardView
import java.io.IOException
import java.util.Locale

class MainActivity : Activity(), UsbCh343Transport.Listener {
    private lateinit var dashboard: DashboardView
    private lateinit var repository: DeviceRepository
    private lateinit var usbTransport: UsbCh343Transport
    private lateinit var localStore: LocalStore

    private var pendingFirmware: ByteArray? = null
    private var pendingDocumentBytes: ByteArray? = null
    private var pendingDocumentMime: String = "application/octet-stream"
    private var pendingDocumentName: String = "device.bin"

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        localStore = LocalStore(this)
        dashboard = DashboardView(this)
        dashboard.setLocalSummary(localStore.latestPresetName())
        dashboard.onAction = { action -> handleAction(action) }
        val scroll = ScrollView(this).apply {
            isFillViewport = true
            clipToPadding = false
            setPadding(0, 0, 0, dp(48f).toInt())
            addView(dashboard, ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        }
        setContentView(scroll)
        repository = DeviceRepository { snapshot -> runOnUiThread { dashboard.render(snapshot) } }
        usbTransport = UsbCh343Transport(this, this)
    }

    override fun onStart() {
        super.onStart()
        usbTransport.start()
    }

    override fun onStop() {
        usbTransport.stop()
        repository.detach("USB session closed")
        super.onStop()
    }

    override fun onDestroy() {
        repository.close()
        super.onDestroy()
    }

    override fun onPermissionRequired(device: UsbDevice) = usbTransport.requestPermission(device)

    override fun onConnected(client: Pm1Client, device: UsbDevice) = repository.attach(client)

    override fun onDisconnected(message: String) = repository.detach(message)

    override fun onTransportError(message: String) =
        runOnUiThread { toast(message, true) }

    private fun handleAction(action: DashboardView.Action) {
        when (action) {
            DashboardView.Action.Refresh -> repository.refresh()
            DashboardView.Action.ToggleMacro -> repository.toggleMacro()
            is DashboardView.Action.Adjust -> nudge(action.key, action.amount)
            is DashboardView.Action.SetParam -> if (BindingCatalog.isBindingKey(action.key)) {
                chooseBinding(action.title, action.key, action.current)
            } else editValue(action.title, action.current) { value ->
                sendParameter(action.key, value)
            }
            is DashboardView.Action.ToggleParam -> repository.toggleParameter(action.key)
            is DashboardView.Action.SelectProfile -> repository.selectProfile(action.profileId)
            is DashboardView.Action.ChooseProfileParam -> chooseProfileValue(action)
            is DashboardView.Action.ToggleProfileParam -> repository.toggleProfileParameter(action.profileId, action.field)
            is DashboardView.Action.Tab -> Unit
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
            DashboardView.Action.SavePreset -> savePreset()
            DashboardView.Action.ApplyPreset -> applyPreset()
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

    private fun chooseBinding(title: String, key: String, current: String) {
        val container = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(20f).toInt(), dp(8f).toInt(), dp(20f).toInt(), 0)
        }
        val input = EditText(this).apply {
            hint = "Type a key, e.g. left control"
            setText(current.takeUnless { it == "Unbound" || it == "вЂ”" } ?: "")
            selectAll()
            inputType = InputType.TYPE_CLASS_TEXT
            isSingleLine = true
        }
        val list = ListView(this)
        val mouseButtonCount = dashboard.availableMouseButtonCount()
        val values = BindingCatalog.filter(input.text.toString(), mouseButtonCount).toMutableList()
        val adapter = ArrayAdapter(this, android.R.layout.simple_list_item_1, values)
        list.adapter = adapter
        container.addView(input, LinearLayout.LayoutParams.MATCH_PARENT, dp(52f).toInt())
        container.addView(list, LinearLayout.LayoutParams.MATCH_PARENT, dp(360f).toInt())

        val dialog = AlertDialog.Builder(this)
            .setTitle("$title  ·  choose key")
            .setView(container)
            .setPositiveButton("USE", null)
            .setNegativeButton("CANCEL", null)
            .create()
        list.setOnItemClickListener { _, _, position, _ ->
            sendParameter(key, values[position])
            dialog.dismiss()
        }
        input.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) = Unit
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {
                values.clear()
                values.addAll(BindingCatalog.filter(s?.toString().orEmpty(), mouseButtonCount))
                adapter.notifyDataSetChanged()
            }
            override fun afterTextChanged(s: Editable?) = Unit
        })
        dialog.setOnShowListener {
            dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
                val normalized = BindingCatalog.normalize(input.text.toString())
                if (normalized == null) {
                    toast("No matching keyboard or mouse button", true)
                } else {
                    sendParameter(key, normalized)
                    dialog.dismiss()
                }
            }
        }
        dialog.show()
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
            else -> null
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

    private fun savePreset() {
        val values = dashboard.presetValues()
        localStore.savePreset("Mobile preset", values)
        dashboard.setLocalSummary(localStore.latestPresetName())
        toast("Preset saved locally")
    }

    private fun applyPreset() {
        val values = localStore.latestPreset()
        if (values.isNullOrEmpty()) {
            toast("No local preset saved yet")
            return
        }
        values.forEach { (key, value) -> repository.setParameter(key, value) }
        toast("Preset sent to ESP32")
    }

    private fun nudge(key: String, amount: Double) {
        val current = dashboard.numericValue(key) ?: return
        val next = (current + amount).coerceIn(
            if (key == "fov") 1.0 else 0.0,
            when (key) {
                "fov" -> 180.0
                "sensitivity", "ads_sensitivity" -> 5.0
                else -> 100.0
            },
        )
        repository.setParameter(key, String.format(Locale.US, "%.2f", next).trimEnd('0').trimEnd('.'))
    }

    private fun openFile(requestCode: Int, mime: String) {
        startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = mime
        }, requestCode)
    }

    private fun createDocument(bytes: ByteArray, mime: String, name: String) {
        pendingDocumentBytes = bytes
        pendingDocumentMime = mime
        pendingDocumentName = name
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
        if (resultCode != RESULT_OK || data?.data == null) return
        val uri = data.data ?: return
        try {
            when (requestCode) {
                REQUEST_IMPORT_FIRMWARE -> {
                    val bytes = readUri(uri)
                    ProfileFirmwareParser.parse(bytes)
                    pendingFirmware = bytes
                    toast("PMFW validated; tap UPLOAD to send it to ESP32")
                }
                REQUEST_IMPORT_ARCHIVE -> repository.uploadArchive(readUri(uri)) { message ->
                    runOnUiThread { toast(message, message != "Device archive uploaded") }
                }
                REQUEST_CREATE_DOCUMENT -> {
                    val bytes = pendingDocumentBytes ?: return
                    contentResolver.openOutputStream(uri)?.use { it.write(bytes) }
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

    private fun toast(message: String, error: Boolean = false) {
        Toast.makeText(this, message, if (error) Toast.LENGTH_LONG else Toast.LENGTH_SHORT).show()
    }

    private fun dp(value: Float): Float = value * resources.displayMetrics.density

    private companion object {
        const val REQUEST_IMPORT_FIRMWARE = 100
        const val REQUEST_IMPORT_ARCHIVE = 101
        const val REQUEST_CREATE_DOCUMENT = 102
    }
}
