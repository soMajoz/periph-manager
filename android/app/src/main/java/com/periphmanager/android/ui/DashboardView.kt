package com.periphmanager.android.ui

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.graphics.Typeface
import android.view.MotionEvent
import android.view.View
import com.periphmanager.android.state.DeviceSnapshot
import com.periphmanager.android.transport.FirmwareProfile
import org.json.JSONArray
import org.json.JSONObject
import java.util.Locale

/**
 * Mobile control surface matching the desktop CONTROL layout.  It stays a
 * single Canvas view to keep rendering predictable on API 23-35; the parent
 * ScrollView provides access to the long profile/control cards on small phones.
 */
class DashboardView(context: Context) : View(context) {
    private data class ModuleAvailability(
        val sights: List<String>,
        val muzzles: List<String>,
        val burst: Boolean,
        val gas: Boolean,
        val extendedMags: Boolean,
    )

    enum class Page { CONTROL, PRESETS, PROFILE_FIRMWARE }

    sealed interface Action {
        data object Refresh : Action
        data object ToggleMacro : Action
        data class Adjust(val key: String, val amount: Double) : Action
        data class SetParam(val key: String, val title: String, val current: String) : Action
        data class ToggleParam(val key: String) : Action
        data class SelectProfile(val profileId: String) : Action
        data class ChooseProfileParam(
            val profileId: String,
            val field: String,
            val title: String,
            val current: String,
            val options: List<String>,
        ) : Action
        data class ToggleProfileParam(val profileId: String, val field: String) : Action
        data class Tab(val page: Page) : Action
        data object ImportFirmware : Action
        data object UploadFirmware : Action
        data object DownloadFirmware : Action
        data object ExportArchive : Action
        data object ImportArchive : Action
        data object SavePreset : Action
        data object ApplyPreset : Action
    }

    var onAction: ((Action) -> Unit)? = null
    private var snapshot = DeviceSnapshot()
    private var page = Page.CONTROL
    private var latestPresetName: String? = null
    private val density = resources.displayMetrics.density
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val hitTargets = mutableListOf<Pair<RectF, Action>>()
    private var measuredLayoutKey = ""

    fun render(next: DeviceSnapshot) {
        snapshot = next
        val availability = moduleAvailability(activeProfileId())
        val nextLayoutKey = "${page}:${profiles().size}:${activeProfileId()}:" +
            "${availability.sights.size}:${availability.muzzles.size}:" +
            "${availability.burst}:${availability.gas}:${availability.extendedMags}"
        if (nextLayoutKey != measuredLayoutKey) {
            measuredLayoutKey = nextLayoutKey
            requestLayout()
        }
        postInvalidateOnAnimation()
    }

    fun setLocalSummary(presetName: String?) {
        latestPresetName = presetName
        postInvalidateOnAnimation()
    }

    fun numericValue(key: String): Double? = snapshot.params[key]?.toDoubleOrNull()

    /** Number learned from the ESP32 HID descriptor; zero means old firmware. */
    fun availableMouseButtonCount(): Int = snapshot.host?.buttonCount?.takeIf { it > 0 } ?: 32

    /** Values used by the local preset helper; the ESP32 remains authoritative. */
    fun presetValues(): Map<String, String> = snapshot.params.filterKeys {
        it == "sensitivity" || it == "ads_sensitivity" || it == "fov" ||
            it == "crouch_enabled" || it == "humanizer_enabled" ||
            it == "humanizer_strength" || it == "ads_only" || it == "hipfire_en"
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val width = MeasureSpec.getSize(widthMeasureSpec)
        // Match the cards' actual content height.  Keeping this derived from
        // the profile count avoids both clipping the last card and leaving a
        // large dead area after it on long profile lists.
        val profileCount = profiles().size.coerceAtLeast(1)
        val availability = moduleAvailability(activeProfileId())
        val moduleRows = 1 + (if (availability.sights.size > 1) 1 else 0) +
            (if (availability.muzzles.size > 1) 1 else 0) +
            (if (availability.burst) 1 else 0) + (if (availability.gas) 1 else 0) +
            (if (availability.extendedMags) 1 else 0) +
            (if (profiles().firstOrNull { it.id == activeProfileId() }?.semiAuto == true) 1 else 0) + 1
        // The cards below are deliberately sized from their real content.  In
        // particular, Active Controls is compact enough for a phone while the
        // profile/module cards still grow with the controller-owned package.
        val controlHeight = 1208f + profileCount * 45f + moduleRows * 35f
        val desiredHeight = dp(if (page == Page.CONTROL) controlHeight else 760f).toInt()
        val height = when (MeasureSpec.getMode(heightMeasureSpec)) {
            MeasureSpec.EXACTLY -> MeasureSpec.getSize(heightMeasureSpec)
            // This view is the sole child of a ScrollView.  Returning the
            // full desired height for AT_MOST is required; clamping here
            // silently cuts off the cards below the viewport.
            MeasureSpec.AT_MOST -> desiredHeight
            else -> desiredHeight
        }
        setMeasuredDimension(width, height)
    }

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val width = width.toFloat()
        val padding = dp(16f)
        canvas.drawColor(BACKGROUND)
        hitTargets.clear()

        text(canvas, "PERIPHERAL MANAGER", padding, dp(30f), 20f, TEXT, true)
        text(canvas, "DEVICE CONTROL PANEL · ESP32 IS STATE AUTHORITY", padding, dp(51f), 10f, MUTED, false)
        statusPill(canvas, width - dp(141f), dp(20f), if (snapshot.connected) "CONNECTED" else "WAITING", snapshot.connected)
        drawTabs(canvas, width, dp(67f), padding)

        when (page) {
            Page.CONTROL -> drawControl(canvas, width, padding)
            Page.PRESETS -> drawPresets(canvas, width, padding)
            Page.PROFILE_FIRMWARE -> drawFirmware(canvas, width, padding)
        }
    }

    private fun drawTabs(canvas: Canvas, width: Float, y: Float, padding: Float) {
        val labels = listOf("CONTROL", "PRESETS", "PROFILE FW")
        val available = width - padding * 2
        val gap = dp(4f)
        val tabWidth = (available - gap * 2f) / 3f
        labels.forEachIndexed { index, label ->
            val x = padding + index * (tabWidth + gap)
            val selected = page.ordinal == index
            val bounds = RectF(x, y, x + tabWidth, y + dp(32f))
            button(canvas, bounds, label, Action.Tab(Page.values()[index]), selected)
        }
    }

    private fun drawControl(canvas: Canvas, width: Float, padding: Float) {
        val cardWidth = width - padding * 2f
        var y = dp(112f)
        y = connectionCard(canvas, padding, y, cardWidth)
        y += dp(10f)
        y = baseSettingsCard(canvas, padding, y, cardWidth)
        y += dp(10f)
        y = profileLibraryCard(canvas, padding, y, cardWidth)
        y += dp(10f)
        y = activeModulesCard(canvas, padding, y, cardWidth)
        y += dp(10f)
        y = activeControlsCard(canvas, padding, y, cardWidth)
        y += dp(10f)
        deviceStateCard(canvas, padding, y, cardWidth)
    }

    private fun connectionCard(canvas: Canvas, x: Float, y: Float, width: Float): Float {
        val height = dp(174f)
        card(canvas, x, y, width, height)
        sectionTitle(canvas, "DEVICE CONNECTION", x + dp(14f), y + dp(25f))
        text(canvas, snapshot.transportLabel, x + dp(14f), y + dp(55f), 17f, TEXT, true)
        text(canvas, snapshot.status, x + dp(14f), y + dp(79f), 12f, if (snapshot.lastError == null) MUTED else ERROR, false)
        val runtime = snapshot.runtime
        text(canvas, "ACTIVE PROFILE", x + dp(14f), y + dp(112f), 9f, MUTED, true)
        text(canvas, runtime?.activeProfile ?: "—", x + dp(14f), y + dp(132f), 13f, TEXT, false)
        text(canvas, "HOST", x + width / 2f, y + dp(112f), 9f, MUTED, true)
        val hostLabel = snapshot.host?.let {
            if (!it.mouseActive) "STANDBY" else if (it.buttonCount > 0) "MOUSE · ${it.buttonCount} BTN" else "MOUSE ACTIVE"
        } ?: "STANDBY"
        text(canvas, hostLabel, x + width / 2f, y + dp(132f), 13f, TEXT, false)
        button(canvas, RectF(x + width - dp(128f), y + dp(140f), x + width - dp(12f), y + dp(168f)), "REFRESH", Action.Refresh)
        return y + height
    }

    private fun baseSettingsCard(canvas: Canvas, x: Float, y: Float, width: Float): Float {
        val height = dp(170f)
        card(canvas, x, y, width, height)
        sectionTitle(canvas, "BASE SETTINGS", x + dp(14f), y + dp(25f))
        text(canvas, "Global parameters for the active prepared profile", x + dp(14f), y + dp(45f), 10f, MUTED, false)
        settingRow(canvas, x, y + dp(55f), width, "Sensitivity", "sensitivity", 0.01)
        settingRow(canvas, x, y + dp(96f), width, "ADS sensitivity", "ads_sensitivity", 0.01)
        settingRow(canvas, x, y + dp(137f), width, "Field of View", "fov", 1.0)
        return y + height
    }

    private fun profileLibraryCard(canvas: Canvas, x: Float, y: Float, width: Float): Float {
        val profiles = profiles()
        val height = dp((90 + profiles.size * 45).toFloat())
        card(canvas, x, y, width, height)
        sectionTitle(canvas, "PROFILE LIBRARY", x + dp(14f), y + dp(25f))
        text(canvas, "Choose the active controller profile", x + dp(14f), y + dp(45f), 10f, MUTED, false)
        if (profiles.isEmpty()) {
            text(canvas, "Import or upload a validated .pmfw package", x + dp(14f), y + dp(73f), 12f, MUTED, false)
        } else {
            profiles.forEachIndexed { index, profile ->
                val rowY = y + dp(55f + index * 45f)
                val selected = profile.id == activeProfileId()
                val label = if (profile.label == profile.id) profile.id else "${profile.label}  ·  ${profile.id}"
                button(canvas, RectF(x + dp(12f), rowY, x + width - dp(12f), rowY + dp(37f)), label, Action.SelectProfile(profile.id), selected)
            }
        }
        return y + height
    }

    private fun activeModulesCard(canvas: Canvas, x: Float, y: Float, width: Float): Float {
        val profile = profiles().firstOrNull { it.id == activeProfileId() } ?: profiles().firstOrNull()
        val availability = profile?.let { moduleAvailability(it.id) }
        val fields = buildList {
            add("bind")
            if (availability?.sights?.size ?: 0 > 1) add("sight")
            if (availability?.muzzles?.size ?: 0 > 1) add("muzzle")
            if (availability?.burst == true) add("burst")
            if (availability?.gas == true) add("gas")
            if (availability?.extendedMags == true) add("extmag")
            if (profile?.semiAuto == true) add("clicker")
            add("hipfire")
        }
        val height = dp((88 + fields.size * 35).toFloat())
        card(canvas, x, y, width, height)
        sectionTitle(canvas, "ACTIVE PROFILE MODULES", x + dp(14f), y + dp(25f))
        if (profile == null) {
            text(canvas, "Select a profile to configure its modules", x + dp(14f), y + dp(58f), 12f, MUTED, false)
            return y + dp(90f)
        }
        text(canvas, profile.label, x + dp(14f), y + dp(48f), 14f, TEXT, true)
        fields.forEachIndexed { index, field ->
            val rowY = y + dp(68f + index * 35f)
            val key = "w_${profile.id}_$field"
            val value = profileModuleValue(profile.id, field)
            val label = profileFieldLabel(field)
            text(canvas, label, x + dp(14f), rowY + dp(21f), 12f, TEXT, false)
            if (field == "sight" || field == "muzzle") {
                button(canvas, RectF(x + width - dp(156f), rowY + dp(3f), x + width - dp(12f), rowY + dp(31f)), value, Action.ChooseProfileParam(profile.id, field, label, value, profileOptions(profile.id, field)), false)
            } else if (field == "bind") {
                button(canvas, RectF(x + width - dp(156f), rowY + dp(3f), x + width - dp(12f), rowY + dp(31f)), value, Action.SetParam("w_${profile.id.replace(' ', '_')}_bind", label, value), false)
            } else if (field == "hipfire") {
                val display = value.toDoubleOrNull()?.let { String.format(Locale.US, "%.2f", it) } ?: value
                button(canvas, RectF(x + width - dp(190f), rowY + dp(3f), x + width - dp(12f), rowY + dp(31f)), display, Action.SetParam(key, label, display), false)
            } else {
                button(canvas, RectF(x + width - dp(156f), rowY + dp(3f), x + width - dp(12f), rowY + dp(31f)), if (value == "1") "ON" else "OFF", Action.ToggleProfileParam(profile.id, field), value == "1")
            }
        }
        return y + height
    }

    private fun activeControlsCard(canvas: Canvas, x: Float, y: Float, width: Float): Float {
        // Keep this order and wording in sync with the desktop Active Controls
        // panel.  Every value is read from the ESP32 snapshot; the phone only
        // sends an explicit edit when the user taps a control.
        val height = dp(370f)
        card(canvas, x, y, width, height)
        sectionTitle(canvas, "ACTIVE CONTROLS", x + dp(14f), y + dp(25f))
        text(canvas, "Global behavior and input bindings", x + dp(14f), y + dp(45f), 10f, MUTED, false)
        val bindX = x + width - dp(156f)
        val bindWidth = dp(144f)
        val first = y + dp(57f)

        activeBindingRow(canvas, x, first, width, "Profile cycle - hold + wheel", "cycle_bind", "Profile cycle")

        val executionY = first + dp(36f)
        // The status itself is the pause/toggle control.  Keeping the binding
        // button separate prevents accidental toggles while choosing a key.
        val enabled = boolParam("macro_enabled") || snapshot.runtime?.macroEnabled == true
        val executionBounds = RectF(x + dp(12f), executionY + dp(2f), bindX - dp(8f), executionY + dp(32f))
        paint.color = SURFACE_RAISED
        canvas.drawRoundRect(executionBounds, dp(6f), dp(6f), paint)
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = dp(1f)
        paint.color = BORDER
        canvas.drawRoundRect(executionBounds, dp(6f), dp(6f), paint)
        paint.style = Paint.Style.FILL
        text(canvas, "Execution pause / toggle", executionBounds.left + dp(10f), executionY + dp(16f), 10f, TEXT, false)
        text(canvas, if (enabled) "RUNNING" else "PAUSED", executionBounds.left + dp(10f), executionY + dp(28f), 8f, if (enabled) GREEN else MUTED, true)
        hitTargets += executionBounds to Action.ToggleMacro
        bindingButton(canvas, bindX, executionY, bindWidth, "toggle_bind", "Execution pause")

        activeToggleBindingRow(canvas, x, first + dp(72f), width, "Crouch modifier", "crouch_enabled", "crouch_bind", "Crouch")
        activeNumericToggleRow(canvas, x, first + dp(108f), width, "Motion smoothing", "humanizer_enabled", "humanizer_strength")
        activeToggleBindingRow(canvas, x, first + dp(144f), width, "Only while aiming", "ads_only", "ads_bind", "ADS")
        activeCheckboxRow(canvas, x, first + dp(180f), "Hip-fire mode", "hipfire_en")
        settingRow(canvas, x, first + dp(216f), width, "ST % (Crouch Timing)", "stp_crouch", 1.0)
        settingRow(canvas, x, first + dp(257f), width, "ST % (Stand Timing)", "stp_stand", 1.0)

        return y + height
    }

    private fun activeBindingRow(canvas: Canvas, x: Float, y: Float, width: Float, label: String, key: String, title: String) {
        text(canvas, label, x + dp(14f), y + dp(21f), 12f, TEXT, false)
        bindingButton(canvas, x + width - dp(156f), y, dp(144f), key, title)
    }

    private fun activeToggleBindingRow(canvas: Canvas, x: Float, y: Float, width: Float, label: String, toggleKey: String, bindingKey: String, bindingTitle: String) {
        checkbox(canvas, x + dp(14f), y + dp(9f), boolParam(toggleKey), Action.ToggleParam(toggleKey))
        text(canvas, label, x + dp(40f), y + dp(21f), 12f, TEXT, false)
        bindingButton(canvas, x + width - dp(156f), y, dp(144f), bindingKey, bindingTitle)
    }

    private fun activeNumericToggleRow(canvas: Canvas, x: Float, y: Float, width: Float, label: String, toggleKey: String, numericKey: String) {
        checkbox(canvas, x + dp(14f), y + dp(9f), boolParam(toggleKey), Action.ToggleParam(toggleKey))
        text(canvas, label, x + dp(40f), y + dp(21f), 12f, TEXT, false)
        val value = displayParam(numericKey)
        button(canvas, RectF(x + width - dp(190f), y + dp(4f), x + width - dp(12f), y + dp(34f)), value, Action.SetParam(numericKey, label, value), false)
    }

    private fun activeCheckboxRow(canvas: Canvas, x: Float, y: Float, label: String, key: String) {
        checkbox(canvas, x + dp(14f), y + dp(9f), boolParam(key), Action.ToggleParam(key))
        text(canvas, label, x + dp(40f), y + dp(21f), 12f, TEXT, false)
    }

    private fun bindingButton(canvas: Canvas, x: Float, y: Float, width: Float, key: String, title: String) {
        val value = snapshot.params[key] ?: "Unbound"
        button(canvas, RectF(x, y + dp(3f), x + width, y + dp(31f)), value, Action.SetParam(key, title, value), false)
    }

    private fun deviceStateCard(canvas: Canvas, x: Float, y: Float, width: Float) {
        val height = dp(150f)
        card(canvas, x, y, width, height)
        sectionTitle(canvas, "DEVICE STATE", x + dp(14f), y + dp(25f))
        val caps = snapshot.capabilities
        val storage = caps?.let { "${it.activeBytes} B active · ${it.freeBytes} B free" } ?: "not read yet"
        text(canvas, storage, x + dp(14f), y + dp(55f), 13f, TEXT, false)
        text(canvas, "Runtime and parameters are read from ESP32", x + dp(14f), y + dp(79f), 11f, MUTED, false)
        button(canvas, RectF(x + dp(12f), y + dp(97f), x + width / 2f - dp(6f), y + dp(132f)), "EXPORT ARCHIVE", Action.ExportArchive)
        button(canvas, RectF(x + width / 2f + dp(6f), y + dp(97f), x + width - dp(12f), y + dp(132f)), "IMPORT ARCHIVE", Action.ImportArchive)
    }

    private fun drawPresets(canvas: Canvas, width: Float, padding: Float) {
        val cardWidth = width - padding * 2f
        val y = dp(112f)
        card(canvas, padding, y, cardWidth, dp(300f))
        sectionTitle(canvas, "SAVED PRESETS", padding + dp(14f), y + dp(25f))
        text(canvas, "Reuse base settings without making the phone the state authority", padding + dp(14f), y + dp(50f), 11f, MUTED, false)
        text(canvas, "Current ESP32 values", padding + dp(14f), y + dp(90f), 10f, MUTED, true)
        text(canvas, "Sensitivity  ${snapshot.params["sensitivity"] ?: "—"}", padding + dp(14f), y + dp(116f), 13f, TEXT, false)
        text(canvas, "ADS  ${snapshot.params["ads_sensitivity"] ?: "—"}", padding + dp(14f), y + dp(141f), 13f, TEXT, false)
        text(canvas, "FOV  ${snapshot.params["fov"] ?: "—"}", padding + dp(14f), y + dp(166f), 13f, TEXT, false)
        text(canvas, "Latest: ${latestPresetName ?: "none"}", padding + dp(14f), y + dp(190f), 11f, MUTED, false)
        button(canvas, RectF(padding + dp(14f), y + dp(205f), padding + cardWidth / 2f - dp(8f), y + dp(242f)), "SAVE PRESET", Action.SavePreset)
        button(canvas, RectF(padding + cardWidth / 2f + dp(8f), y + dp(205f), padding + cardWidth - dp(14f), y + dp(242f)), "APPLY PRESET", Action.ApplyPreset)
    }

    private fun drawFirmware(canvas: Canvas, width: Float, padding: Float) {
        val cardWidth = width - padding * 2f
        val y = dp(112f)
        val firmware = snapshot.firmware
        card(canvas, padding, y, cardWidth, dp(300f))
        sectionTitle(canvas, "PROFILE FIRMWARE", padding + dp(14f), y + dp(25f))
        text(canvas, "Validated PMFW package owned by the controller", padding + dp(14f), y + dp(50f), 11f, MUTED, false)
        text(canvas, firmware?.let { "${it.profiles.size} profiles · ${it.sizeBytes} bytes" } ?: "No PMFW package loaded", padding + dp(14f), y + dp(90f), 14f, TEXT, true)
        firmware?.profiles?.take(4)?.forEachIndexed { index, profile ->
            text(canvas, "${profile.label} · ${profile.shots} shots · ${profile.patternPoints} points", padding + dp(14f), y + dp(120f + index * 25f), 11f, TEXT, false)
        }
        button(canvas, RectF(padding + dp(14f), y + dp(220f), padding + dp(164f), y + dp(257f)), "IMPORT .PMFW", Action.ImportFirmware)
        button(canvas, RectF(padding + dp(172f), y + dp(220f), padding + dp(322f), y + dp(257f)), "UPLOAD", Action.UploadFirmware)
        button(canvas, RectF(padding + dp(330f), y + dp(220f), padding + cardWidth - dp(14f), y + dp(257f)), "DOWNLOAD", Action.DownloadFirmware)
    }

    private fun settingRow(canvas: Canvas, x: Float, top: Float, width: Float, label: String, key: String, amount: Double) {
        val value = snapshot.params[key] ?: "—"
        text(canvas, label, x + dp(14f), top + dp(21f), 13f, TEXT, false)
        if (key == "sensitivity" || key == "ads_sensitivity" || key == "fov" ||
            key == "humanizer_strength" || key == "hipfire_mult" ||
            key == "stp_crouch" || key == "stp_stand"
        ) {
            val displayValue = displayParam(key)
            button(
                canvas,
                RectF(x + width - dp(190f), top + dp(4f), x + width - dp(12f), top + dp(34f)),
                displayValue,
                Action.SetParam(key, label, displayValue),
                false,
            )
            return
        }
        button(canvas, RectF(x + width - dp(156f), top + dp(4f), x + width - dp(84f), top + dp(34f)), "−", Action.Adjust(key, -amount))
        button(canvas, RectF(x + width - dp(76f), top + dp(4f), x + width - dp(4f), top + dp(34f)), "+", Action.Adjust(key, amount))
    }

    private fun profiles(): List<FirmwareProfile> {
        val firmwareProfiles = snapshot.firmware?.profiles.orEmpty().filter { isSelectableProfile(it.id) }
        val profileNames = runCatching {
            val raw = snapshot.params["profile_names"].orEmpty()
            if (raw.isBlank()) emptyMap() else buildMap {
                val obj = JSONObject(raw)
                obj.keys().forEach { key -> if (isSelectableProfile(key)) put(key, obj.optString(key).ifBlank { key }) }
            }
        }.getOrDefault(emptyMap())
        val fallbackIds = jsonArray(snapshot.params["profile_order"]).toMutableList().apply {
            snapshot.params["active_weapon"]?.takeIf { it.isNotBlank() }?.let { if (it !in this) add(it) }
            snapshot.params.keys.mapNotNull { key ->
                key.takeIf { it.startsWith("w_") }?.removePrefix("w_")?.substringBeforeLast('_')
            }.forEach { if (it !in this) add(it) }
        }
        // Once PMFW is present the controller package is authoritative.  Do
        // not merge stale profile_order/profile_names entries from an older
        // session into the live picker (this was the source of the phantom
        // `T1_SMG - T1_SMG` tile).
        val fallbackProfiles = if (snapshot.firmware == null) {
            fallbackIds.filter(::isSelectableProfile).map { id ->
                FirmwareProfile(id, profileNames[id] ?: id.replace('_', ' '), false, 0, 1, 1, 100f, 1f)
            }
        } else emptyList()
        val byId = (firmwareProfiles + fallbackProfiles).distinctBy { it.id }.associateBy { it.id }
        val order = jsonArray(snapshot.params["profile_order"])
        return order.filter(::isSelectableProfile).mapNotNull { byId[it] } + byId.values.filter { isSelectableProfile(it.id) && it.id !in order }
    }

    private fun activeProfileId(): String = snapshot.runtime?.activeProfile?.takeIf { it.isNotBlank() && isSelectableProfile(it) }
        ?: snapshot.params["active_weapon"]?.takeIf { it.isNotBlank() && isSelectableProfile(it) }
        ?: profiles().firstOrNull()?.id.orEmpty()

    private fun isSelectableProfile(id: String): Boolean = id.replace('_', ' ').trim().equals("T1 SMG", ignoreCase = true).not()

    private fun profileOptions(profileId: String, field: String): List<String> = when (field) {
        "sight" -> moduleAvailability(profileId).sights
        "muzzle" -> moduleAvailability(profileId).muzzles
        else -> emptyList()
    }

    private fun profileFieldLabel(field: String): String = when (field) {
        "muzzle" -> "Muzzle"
        "burst" -> "Burst module"
        "gas" -> "Gas compression"
        "extmag" -> "Extended mags"
        "clicker" -> "Auto clicker"
        "hipfire" -> "Hip-fire scale"
        "bind" -> "Activation binding"
        else -> field.replaceFirstChar { it.uppercase() }
    }

    private fun defaultProfileValue(field: String): String = when (field) {
        "sight" -> "None"
        "muzzle" -> "None"
        "bind" -> "Unbound"
        "hipfire" -> "1.00"
        else -> "0"
    }

    private fun moduleAvailability(profileId: String): ModuleAvailability {
        snapshot.firmware?.profiles?.firstOrNull { sameProfile(it.id, profileId) }?.let {
            return moduleAvailabilityFromCapabilities(it.capabilities)
        }

        // Unknown profiles are intentionally conservative: only the persisted
        // "None" values remain selectable until the controller supplies a
        // validated capability set.
        return ModuleAvailability(listOf("None"), listOf("None"), false, false, false)
    }

    private fun moduleAvailabilityFromCapabilities(capabilities: Int): ModuleAvailability {
        val sights = buildList {
            if (capabilities and (CAP_HOLOSIGHT or CAP_SIMPLE_SIGHT or CAP_SMALL_SCOPE or CAP_X8_SCOPE or CAP_X16_SCOPE or CAP_HANDMADE_SIGHT) != 0) add("None")
            if (capabilities and CAP_HOLOSIGHT != 0) add("Holosight")
            if (capabilities and CAP_SIMPLE_SIGHT != 0) add("Simple Sight")
            if (capabilities and CAP_SMALL_SCOPE != 0) add("Small Scope")
            if (capabilities and CAP_HANDMADE_SIGHT != 0) add("Handmade")
            if (capabilities and CAP_X8_SCOPE != 0) add("X8 Scope")
            if (capabilities and CAP_X16_SCOPE != 0) add("X16 Scope")
        }
        return ModuleAvailability(
            sights = sights,
            muzzles = buildList {
                add("None")
                if (capabilities and CAP_MUZZLE_BRAKE != 0) add("Muzzle Brake")
                if (capabilities and CAP_MUZZLE_BOOST != 0) add("Muzzle Boost")
                if (capabilities and CAP_SILENCER != 0) add("Silencer")
            },
            burst = capabilities and CAP_BURST_MODULE != 0,
            gas = capabilities and CAP_GAS_COMPRESSION != 0,
            extendedMags = capabilities and CAP_EXTENDED_MAGS != 0,
        )
    }

    private fun sameProfile(left: String, right: String): Boolean =
        left.replace('_', ' ').equals(right.replace('_', ' '), ignoreCase = true)

    private fun profileModuleValue(profileId: String, field: String): String {
        val keyBase = "w_${profileId.replace(' ', '_')}"
        return when (field) {
            "silencer" -> if (snapshot.params["${keyBase}_muzzle"].isSilencerValue()) "1" else "0"
            "muzzle_boost" -> if (snapshot.params["${keyBase}_muzzle"].equals("Muzzle Boost", true)) "1" else "0"
            "sight" -> {
                val sight = snapshot.params["${keyBase}_sight"] ?: defaultProfileValue(field)
                sight.takeIf { it in moduleAvailability(profileId).sights } ?: "None"
            }
            "muzzle" -> {
                val muzzle = snapshot.params["${keyBase}_muzzle"] ?: defaultProfileValue(field)
                muzzle.takeIf { it in moduleAvailability(profileId).muzzles } ?: "None"
            }
            else -> snapshot.params["${keyBase}_$field"] ?: defaultProfileValue(field)
        }
    }

    private fun String?.isSilencerValue(): Boolean = this.equals("Silencer", true) ||
        this.equals("Oil Silencer", true) || this.equals("Soda Silencer", true)

    private fun boolParam(key: String): Boolean = snapshot.params[key] == "1" || snapshot.params[key].equals("true", true)

    private fun displayParam(key: String): String {
        val raw = snapshot.params[key] ?: "-"
        val value = raw.toDoubleOrNull() ?: return raw
        val format = when (key) {
            "sensitivity", "ads_sensitivity", "humanizer_strength", "hipfire_mult" -> "%.2f"
            "fov", "stp_crouch", "stp_stand" -> "%.0f"
            else -> return raw
        }
        return String.format(Locale.US, format, value)
    }

    private fun jsonArray(raw: String?): List<String> = runCatching {
        if (raw.isNullOrBlank()) emptyList() else buildList {
            val array = JSONArray(raw)
            repeat(array.length()) { add(array.optString(it)) }
        }
    }.getOrDefault(emptyList())

    private fun card(canvas: Canvas, x: Float, y: Float, width: Float, height: Float) {
        paint.color = SURFACE
        canvas.drawRoundRect(RectF(x, y, x + width, y + height), dp(9f), dp(9f), paint)
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = dp(1f)
        paint.color = BORDER
        canvas.drawRoundRect(RectF(x, y, x + width, y + height), dp(9f), dp(9f), paint)
        paint.style = Paint.Style.FILL
    }

    private fun sectionTitle(canvas: Canvas, value: String, x: Float, y: Float) = text(canvas, value, x, y, 11f, MUTED, true)

    private fun button(canvas: Canvas, bounds: RectF, label: String, action: Action? = null, selected: Boolean = false) {
        paint.color = if (selected) SELECTED else SURFACE_RAISED
        canvas.drawRoundRect(bounds, dp(6f), dp(6f), paint)
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = dp(1f)
        paint.color = ACCENT
        canvas.drawRoundRect(bounds, dp(6f), dp(6f), paint)
        paint.style = Paint.Style.FILL
        text(canvas, label, bounds.centerX(), bounds.centerY() + dp(4f), 10f, TEXT, true, Paint.Align.CENTER)
        if (action != null) hitTargets += bounds to action
    }

    private fun checkbox(canvas: Canvas, x: Float, y: Float, checked: Boolean, action: Action) {
        val bounds = RectF(x, y, x + dp(16f), y + dp(16f))
        paint.color = if (checked) SELECTED else SURFACE_RAISED
        canvas.drawRoundRect(bounds, dp(5f), dp(5f), paint)
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = dp(1f)
        paint.color = if (checked) ACCENT else BORDER
        canvas.drawRoundRect(bounds, dp(5f), dp(5f), paint)
        if (checked) {
            paint.strokeWidth = dp(1.5f)
            paint.strokeCap = Paint.Cap.ROUND
            canvas.drawLine(x + dp(4f), y + dp(8f), x + dp(7f), y + dp(11f), paint)
            canvas.drawLine(x + dp(7f), y + dp(11f), x + dp(12f), y + dp(5f), paint)
            paint.strokeCap = Paint.Cap.BUTT
        }
        paint.style = Paint.Style.FILL
        hitTargets += RectF(x - dp(5f), y - dp(5f), x + dp(21f), y + dp(21f)) to action
    }

    private fun statusPill(canvas: Canvas, x: Float, y: Float, label: String, active: Boolean) {
        paint.color = if (active) SURFACE_RAISED else SURFACE
        canvas.drawRoundRect(RectF(x, y, x + dp(129f), y + dp(24f)), dp(12f), dp(12f), paint)
        text(canvas, label, x + dp(64.5f), y + dp(17f), 10f, if (active) ACCENT else MUTED, true, Paint.Align.CENTER)
    }

    private fun text(canvas: Canvas, value: String, x: Float, y: Float, size: Float, color: Int, bold: Boolean, align: Paint.Align = Paint.Align.LEFT) {
        paint.typeface = if (bold) Typeface.create(Typeface.DEFAULT, Typeface.BOLD) else Typeface.DEFAULT
        paint.textSize = dp(size)
        paint.color = color
        paint.textAlign = align
        canvas.drawText(value, x, y, paint)
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (event.action != MotionEvent.ACTION_UP) return true
        val target = hitTargets.asReversed().firstOrNull { it.first.contains(event.x, event.y) }
        target?.second?.let { action ->
            if (action is Action.Tab) {
                page = action.page
                requestLayout()
                invalidate()
            }
            onAction?.invoke(action)
        }
        return true
    }

    private fun dp(value: Float): Float = value * density

    companion object {
        private const val CAP_HOLOSIGHT = 1 shl 0
        private const val CAP_SIMPLE_SIGHT = 1 shl 1
        private const val CAP_SMALL_SCOPE = 1 shl 2
        private const val CAP_X8_SCOPE = 1 shl 3
        private const val CAP_X16_SCOPE = 1 shl 4
        private const val CAP_HANDMADE_SIGHT = 1 shl 5
        private const val CAP_MUZZLE_BRAKE = 1 shl 6
        private const val CAP_MUZZLE_BOOST = 1 shl 7
        private const val CAP_SILENCER = 1 shl 8
        private const val CAP_BURST_MODULE = 1 shl 9
        private const val CAP_GAS_COMPRESSION = 1 shl 10
        private const val CAP_EXTENDED_MAGS = 1 shl 11
        private const val BACKGROUND = 0xFF070B13.toInt()
        private const val SURFACE = 0xFF0B121E.toInt()
        private const val SURFACE_RAISED = 0xFF101A2A.toInt()
        private const val SELECTED = 0xFF193968.toInt()
        private const val BORDER = 0xFF264164.toInt()
        private const val MUTED = 0xFF7E9ECF.toInt()
        private const val TEXT = 0xFFF4F8FF.toInt()
        private const val ACCENT = 0xFF4EA3FF.toInt()
        private const val GREEN = 0xFF4ADC9C.toInt()
        private const val ERROR = 0xFFFF7474.toInt()
    }
}
