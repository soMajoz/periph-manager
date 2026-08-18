package com.periphmanager.android.ui

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Typeface
import android.os.SystemClock
import android.view.MotionEvent
import android.view.View
import com.periphmanager.android.BleConnectionMode
import com.periphmanager.android.state.DeviceSnapshot
import com.periphmanager.android.state.CalibrationStore
import com.periphmanager.android.state.GamepadMappingSnapshot
import com.periphmanager.android.transport.GamepadCaptureEvent
import com.periphmanager.android.transport.ControllerContext
import com.periphmanager.android.transport.ControllerInputMode
import com.periphmanager.android.transport.FirmwareProfile
import com.periphmanager.android.transport.BleUiState
import com.periphmanager.android.transport.RustModuleCompatibility
import com.periphmanager.android.transport.SessionConsoleEntry
import com.periphmanager.android.transport.SessionConsoleKind
import org.json.JSONArray
import org.json.JSONObject
import java.util.Locale

/**
 * Mobile control surface matching the desktop CONTROL layout.  It stays a
 * single Canvas view to keep rendering predictable on API 23-35; the parent
 * ScrollView provides access to the long profile/control cards on small phones.
 */
class DashboardView(
    context: Context,
    private val calibrationStore: CalibrationStore = CalibrationStore(context),
) : View(context) {
    private data class ModuleAvailability(
        val sights: List<String>,
        val muzzles: List<String>,
        val burst: Boolean,
        val gas: Boolean,
        val extendedMags: Boolean,
    )

    enum class Page { CONTROL, PRESETS, PROFILE_FIRMWARE, CONSOLE, SETTINGS }
    enum class ConsoleViewFilter { ALL, TX, RX, INFO, WARN, ERRORS }

    sealed interface Action {
        data object Refresh : Action
        data object ToggleMacro : Action
        data class Adjust(val key: String, val amount: Double) : Action
        data class SetParam(val key: String, val title: String, val current: String) : Action
        data class SetBooleanParam(val key: String, val value: Boolean) : Action
        data class ToggleParam(val key: String) : Action
        data class SelectProfile(val profileId: String) : Action
        data class RenameProfile(val profileId: String, val currentName: String) : Action
        data class MoveProfile(val profileId: String, val delta: Int) : Action
        data class ChooseProfileParam(
            val profileId: String,
            val field: String,
            val title: String,
            val current: String,
            val options: List<String>,
        ) : Action
        data class ToggleProfileParam(val profileId: String, val field: String) : Action
        data class AdjustCalibration(
            val profileId: String,
            val sight: String,
            val muzzle: String,
            val delta: Float,
        ) : Action
        data class ResetCalibration(
            val profileId: String,
            val sight: String,
            val muzzle: String,
        ) : Action
        data object ExportCalibration : Action
        data class Tab(val page: Page) : Action
        data class Context(val context: ControllerContext) : Action
        data class Connection(val mode: BleConnectionMode) : Action
        data class InputMode(val mode: ControllerInputMode) : Action
        data object PairBle : Action
        data object ForgetBleOwner : Action
        data object ClearConsole : Action
        data class ConsoleFilter(val filter: ConsoleViewFilter) : Action
        data class ChooseParam(
            val key: String,
            val title: String,
            val current: String,
            val options: List<String>,
        ) : Action
        data object ImportFirmware : Action
        data object UploadFirmware : Action
        data object DownloadFirmware : Action
        data object ExportArchive : Action
        data object ImportArchive : Action
        data object CreatePreset : Action
        data class ApplyPreset(val name: String) : Action
        data class RenamePreset(val name: String) : Action
        data class DeletePreset(val name: String) : Action
        data object ImportMethodFiles : Action
        data object ImportMethodFolder : Action
        data class ExportMethodPack(val name: String) : Action
        data class DeleteMethodPack(val name: String) : Action
        data object OpenGamepadBinder : Action
        data object OpenPatternViewer : Action
        data object ClosePatternViewer : Action
        data object TogglePatternViewer : Action
        data object ReseedPatternViewer : Action
        data class Gamepad(val action: GamepadBinderExternalAction) : Action
    }

    var onAction: ((Action) -> Unit)? = null
    private var snapshot = DeviceSnapshot()
    private var page = Page.CONTROL
    private var connectionMode: BleConnectionMode = BleConnectionMode.USB
    private var bleState = BleUiState()
    private var consoleEntries: List<SessionConsoleEntry> = emptyList()
    private var consoleFilter: ConsoleViewFilter = ConsoleViewFilter.ALL
    private val density = resources.displayMetrics.density
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val hitTargets = mutableListOf<Pair<RectF, Action>>()
    private var measuredLayoutKey = ""
    private val gamepadGeometry by lazy { GamepadGeometry.load(context.assets) }
    private val gamepadRenderer by lazy { GamepadBinderRenderer(context.assets, density) }
    private val gamepadBinder = GamepadBinderState()
    private var patternViewerOpen = false
    private var patternViewerRunning = true
    private var patternViewerSeed = 0x41C64E6Du
    private var patternViewerCycle = 1
    private var patternViewerCycleStarted = SystemClock.uptimeMillis()
    private var patternViewerPausedMs = 0f
    private var patternViewerSignature = ""
    private var patternPreview: PatternPreviewModel? = null

    fun render(next: DeviceSnapshot) {
        val sessionLost = snapshot.connected && !next.connected
        snapshot = next
        if (patternViewerOpen) ensurePatternPreview()
        if (gamepadBinder.open) {
            if (sessionLost) gamepadBinder.replaceSession()
            if (next.gamepadMappingFresh) {
                next.gamepadMapping?.let(gamepadBinder::acceptConfirmed)
            } else if (gamepadBinder.fresh) {
                gamepadBinder.markEventGap()
            }
        }
        val availability = moduleAvailability(activeProfileId())
        val nextLayoutKey = "${page}:${profiles().size}:${activeProfileId()}:" +
            "${availability.sights.size}:${availability.muzzles.size}:" +
            "${availability.burst}:${availability.gas}:${availability.extendedMags}:" +
            "${snapshot.archive?.presets?.size ?: 0}:" +
            "${snapshot.methodPacks.size}:${snapshot.methodPacks.values.sumOf { it.size }}"
        if (nextLayoutKey != measuredLayoutKey) {
            measuredLayoutKey = nextLayoutKey
            requestLayout()
        }
        postInvalidateOnAnimation()
    }

    fun setConnectionMode(mode: BleConnectionMode) {
        connectionMode = mode
        postInvalidateOnAnimation()
    }

    fun setConsoleEntries(entries: List<SessionConsoleEntry>) {
        consoleEntries = entries
        if (page == Page.CONSOLE) postInvalidateOnAnimation()
    }

    fun setBleState(state: BleUiState) {
        bleState = state
        if (page == Page.SETTINGS) postInvalidateOnAnimation()
    }

    fun numericValue(key: String): Double? = snapshot.params[key]?.toDoubleOrNull()
        ?: if (key.endsWith("_burst_delay")) 1.43 else null

    fun openGamepadBinder(mapping: GamepadMappingSnapshot? = snapshot.gamepadMapping) {
        gamepadBinder.open(mapping)
        if (!snapshot.gamepadMappingFresh && gamepadBinder.fresh) gamepadBinder.markEventGap()
        postInvalidateOnAnimation()
    }

    fun acceptGamepadCapture(result: Result<GamepadCaptureEvent>) {
        result.onSuccess { event ->
            if (!gamepadBinder.acceptCapture(event)) {
                gamepadBinder.showError("Controller returned a capture for another control")
            }
        }.onFailure { error ->
            gamepadBinder.rejectPending(error.message ?: "Gamepad capture failed")
        }
        postInvalidateOnAnimation()
    }

    fun acceptGamepadMutation(result: Result<Long>) {
        result.onFailure { error ->
            gamepadBinder.rejectPending(error.message ?: "Gamepad mapping change failed")
        }.onSuccess {
            onAction?.invoke(Action.Gamepad(GamepadBinderExternalAction.Refresh))
        }
        postInvalidateOnAnimation()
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
            (if (availability.burst) 2 else 0) + (if (availability.gas) 1 else 0) +
            (if (availability.extendedMags) 1 else 0) +
            (if (profiles().firstOrNull { it.id == activeProfileId() }?.semiAuto == true) 1 else 0) + 1
        // The cards below are deliberately sized from their real content.  In
        // particular, Active Controls is compact enough for a phone while the
        // profile/module cards still grow with the controller-owned package.
        val controlHeight = 1254f + profileCount * 45f + moduleRows * 35f
        val presetCardHeight = maxOf(190f, 128f + (snapshot.archive?.presets?.size ?: 0) * 94f)
        val methodCardHeight = maxOf(190f, 128f + snapshot.methodPacks.size * 94f)
        val firmwareCardHeight = maxOf(300f, 177f + (snapshot.firmware?.profiles?.size ?: 0) * 25f)
        val desiredDp = when (page) {
            Page.CONTROL -> controlHeight + 85f
            Page.PRESETS -> 240f + presetCardHeight + methodCardHeight
            Page.PROFILE_FIRMWARE -> 210f + firmwareCardHeight
            Page.CONSOLE -> 2000f
            else -> 980f
        }
        val desiredHeight = dp(desiredDp).toInt()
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

        if (gamepadBinder.open) {
            val parentView = parent as? View
            val top = parentView?.scrollY?.toFloat() ?: 0f
            val viewportHeight = parentView?.height?.toFloat()?.takeIf { it > 0f } ?: height.toFloat()
            gamepadRenderer.render(
                canvas,
                RectF(0f, top, width, top + viewportHeight),
                gamepadBinder,
                gamepadGeometry,
            )
            snapshot.transfer?.let { drawTransferOverlay(canvas, width, it) }
            return
        }

        text(canvas, "PERIPHERAL MANAGER", padding, dp(30f), 20f, TEXT, true)
        text(canvas, "DEVICE CONTROL PANEL · ESP32 IS STATE AUTHORITY", padding, dp(51f), 10f, MUTED, false)
        statusPill(canvas, width - dp(141f), dp(12f), if (snapshot.connected) "CONNECTED" else "WAITING", snapshot.connected)
        drawTabs(canvas, width, dp(67f), padding)

        when (page) {
            Page.CONTROL -> drawControl(canvas, width, padding)
            Page.PRESETS -> drawPresets(canvas, width, padding)
            Page.PROFILE_FIRMWARE -> drawFirmware(canvas, width, padding)
            Page.CONSOLE -> drawConsole(canvas, width, padding)
            Page.SETTINGS -> drawSettings(canvas, width, padding)
        }
        if (patternViewerOpen) drawPatternViewer(canvas, width)
        snapshot.transfer?.let { drawTransferOverlay(canvas, width, it) }
    }

    private fun drawTabs(canvas: Canvas, width: Float, y: Float, padding: Float) {
        val available = width - padding * 2
        val gap = dp(4f)
        val first = listOf(
            Triple("RUST", Action.Context(ControllerContext.RUST) as Action, page == Page.CONTROL && snapshot.activeContext == ControllerContext.RUST),
            Triple("APEX", Action.Context(ControllerContext.APEX) as Action, page == Page.CONTROL && snapshot.activeContext == ControllerContext.APEX),
            Triple("PRESETS", Action.Tab(Page.PRESETS) as Action, page == Page.PRESETS),
        )
        val firstWidth = (available - gap * 2f) / 3f
        first.forEachIndexed { index, item ->
            val x = padding + index * (firstWidth + gap)
            button(canvas, RectF(x, y, x + firstWidth, y + dp(30f)), item.first, item.second, item.third)
        }
        val second = listOf(
            Triple("PROFILE FW", Page.PROFILE_FIRMWARE, page == Page.PROFILE_FIRMWARE),
            Triple("CONSOLE", Page.CONSOLE, page == Page.CONSOLE),
            Triple("SETTINGS", Page.SETTINGS, page == Page.SETTINGS),
        )
        val secondWidth = (available - gap * 2f) / 3f
        second.forEachIndexed { index, item ->
            val x = padding + index * (secondWidth + gap)
            button(canvas, RectF(x, y + dp(34f), x + secondWidth, y + dp(64f)), item.first, Action.Tab(item.second), item.third)
        }
    }

    private fun drawControl(canvas: Canvas, width: Float, padding: Float) {
        val cardWidth = width - padding * 2f
        if (snapshot.activeContext == ControllerContext.APEX) {
            drawApex(canvas, width, padding)
            return
        }
        var y = dp(150f)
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
        val height = dp(182f)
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
                button(canvas, RectF(x + dp(12f), rowY, x + width - dp(184f), rowY + dp(37f)), label, Action.SelectProfile(profile.id), selected)
                button(canvas, RectF(x + width - dp(178f), rowY, x + width - dp(108f), rowY + dp(37f)), "NAME", Action.RenameProfile(profile.id, profile.label))
                button(canvas, RectF(x + width - dp(102f), rowY, x + width - dp(58f), rowY + dp(37f)), "UP", Action.MoveProfile(profile.id, -1))
                button(canvas, RectF(x + width - dp(52f), rowY, x + width - dp(12f), rowY + dp(37f)), "DN", Action.MoveProfile(profile.id, 1))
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
            if (profile?.id?.replace('_', ' ')?.equals("PROTOTYPE 17", ignoreCase = true) == true) add("firemode")
            if (availability?.burst == true) add("burst")
            val prototype17 = profile?.let { candidate ->
                candidate.id.replace('_', ' ').equals("PROTOTYPE 17", ignoreCase = true) &&
                    profileModuleValue(candidate.id, "firemode")
                        .equals("Burst (3)", ignoreCase = true)
            } == true
            if (availability?.burst == true || prototype17) add("burst_delay")
            if (availability?.gas == true) add("gas")
            if (availability?.extendedMags == true) add("extmag")
            if (profile?.semiAuto == true) add("clicker")
            add("hipfire")
        }
        val height = dp((168 + fields.size * 35).toFloat())
        card(canvas, x, y, width, height)
        sectionTitle(canvas, "ACTIVE PROFILE MODULES", x + dp(14f), y + dp(25f))
        if (profile == null) {
            text(canvas, "Select a profile to configure its modules", x + dp(14f), y + dp(58f), 12f, MUTED, false)
            return y + dp(90f)
        }
        text(canvas, profile.label, x + dp(14f), y + dp(48f), 14f, TEXT, true)
        fields.forEachIndexed { index, field ->
            val rowY = y + dp(68f + index * 35f)
            val key = "w_${profile.id.replace(' ', '_')}_$field"
            val value = profileModuleValue(profile.id, field)
            val label = profileFieldLabel(field)
            text(canvas, label, x + dp(14f), rowY + dp(21f), 12f, TEXT, false)
            if (field == "sight" || field == "muzzle" || field == "firemode") {
                button(canvas, RectF(x + width - dp(156f), rowY + dp(3f), x + width - dp(12f), rowY + dp(31f)), value, Action.ChooseProfileParam(profile.id, field, label, value, profileOptions(profile.id, field)), false)
            } else if (field == "bind") {
                button(canvas, RectF(x + width - dp(156f), rowY + dp(3f), x + width - dp(12f), rowY + dp(31f)), value, Action.SetParam("w_${profile.id.replace(' ', '_')}_bind", label, value), false)
            } else if (field == "hipfire") {
                val display = value.toDoubleOrNull()?.let { String.format(Locale.US, "%.2f", it) } ?: value
                button(canvas, RectF(x + width - dp(190f), rowY + dp(3f), x + width - dp(12f), rowY + dp(31f)), display, Action.SetParam(key, label, display), false)
            } else if (field == "burst_delay") {
                val display = value.toDoubleOrNull()?.let { String.format(Locale.US, "%.2f", it) } ?: "1.43"
                button(canvas, RectF(x + width - dp(190f), rowY + dp(3f), x + width - dp(145f), rowY + dp(31f)), "−", Action.Adjust(key, -0.05), false)
                button(canvas, RectF(x + width - dp(140f), rowY + dp(3f), x + width - dp(67f), rowY + dp(31f)), display, Action.SetParam(key, label, display), display == "1.43")
                button(canvas, RectF(x + width - dp(62f), rowY + dp(3f), x + width - dp(12f), rowY + dp(31f)), "+", Action.Adjust(key, 0.05), false)
            } else {
                button(canvas, RectF(x + width - dp(156f), rowY + dp(3f), x + width - dp(12f), rowY + dp(31f)), if (value == "1") "ON" else "OFF", Action.ToggleProfileParam(profile.id, field), value == "1")
            }
        }
        val sight = profileModuleValue(profile.id, "sight")
        val muzzle = profileModuleValue(profile.id, "muzzle")
        val calibrationY = y + dp(68f + fields.size * 35f)
        val calibration = calibrationStore.multiplier(profile.id, sight, muzzle)
        text(canvas, "Recoil multiplier", x + dp(14f), calibrationY + dp(21f), 12f, TEXT, false)
        button(
            canvas,
            RectF(x + width - dp(190f), calibrationY + dp(3f), x + width - dp(145f), calibrationY + dp(31f)),
            "−",
            Action.AdjustCalibration(profile.id, sight, muzzle, -0.05f),
        )
        button(
            canvas,
            RectF(x + width - dp(140f), calibrationY + dp(3f), x + width - dp(67f), calibrationY + dp(31f)),
            String.format(Locale.US, "%.2fx", calibration),
            Action.ResetCalibration(profile.id, sight, muzzle),
            calibration == 1.0f,
        )
        button(
            canvas,
            RectF(x + width - dp(62f), calibrationY + dp(3f), x + width - dp(12f), calibrationY + dp(31f)),
            "+",
            Action.AdjustCalibration(profile.id, sight, muzzle, 0.05f),
        )
        text(
            canvas,
            "$sight · $muzzle",
            x + dp(14f),
            calibrationY + dp(34f),
            9f,
            MUTED,
            false,
        )
        button(
            canvas,
            RectF(x + dp(12f), calibrationY + dp(45f), x + width - dp(12f), calibrationY + dp(78f)),
            "EXPORT CALIBRATION JSON",
            Action.ExportCalibration,
        )
        return y + height
    }

    private fun activeControlsCard(canvas: Canvas, x: Float, y: Float, width: Float): Float {
        // Keep this order and wording in sync with the desktop Active Controls
        // panel.  Every value is read from the ESP32 snapshot; the phone only
        // sends an explicit edit when the user taps a control.
        val height = dp(452f)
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
        activeNumericToggleRow(canvas, x, first + dp(108f), width, "Trajectory humanization", "humanizer_enabled", "humanizer_strength")
        activeToggleBindingRow(canvas, x, first + dp(144f), width, "Only while aiming", "ads_only", "ads_bind", "ADS")
        activeCheckboxRow(canvas, x, first + dp(180f), "Hip-fire mode", "hipfire_en")
        settingRow(canvas, x, first + dp(216f), width, "ST % (Crouch Timing)", "stp_crouch", 1.0)
        settingRow(canvas, x, first + dp(257f), width, "ST % (Stand Timing)", "stp_stand", 1.0)
        button(
            canvas,
            RectF(x + dp(12f), first + dp(303f), x + width - dp(12f), first + dp(338f)),
            "PATTERN VIEWER",
            Action.OpenPatternViewer,
        )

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
        button(canvas, RectF(x + width - dp(80f), y + dp(4f), x + width - dp(12f), y + dp(34f)), value, Action.SetParam(numericKey, label, value), false)
    }

    private fun activeCheckboxRow(canvas: Canvas, x: Float, y: Float, label: String, key: String) {
        val controllerValuePresent = key in snapshot.params
        checkbox(
            canvas,
            x + dp(14f),
            y + dp(9f),
            controllerValuePresent && boolParam(key),
            if (controllerValuePresent) Action.ToggleParam(key) else null,
        )
        text(canvas, label, x + dp(40f), y + dp(21f), 12f, TEXT, false)
    }

    private data class PreviewBounds(
        val minX: Float,
        val maxX: Float,
        val minY: Float,
        val maxY: Float,
        val verticalSign: Float,
    )

    private fun openPatternViewer() {
        patternViewerOpen = true
        patternViewerRunning = true
        patternViewerSeed = nextPatternSeed(patternViewerSeed)
        patternViewerCycle = 1
        patternViewerPausedMs = 0f
        patternViewerCycleStarted = SystemClock.uptimeMillis()
        ensurePatternPreview(force = true)
        if (patternPreview == null) patternViewerOpen = false
        postInvalidateOnAnimation()
    }

    private fun ensurePatternPreview(force: Boolean = false) {
        val profile = profiles().firstOrNull { sameProfile(it.id, activeProfileId()) }
        val runtimeCrouching = snapshot.runtime?.let { it.crouching || it.keyboardCrouch } ?: false
        val signature = "${profile?.id}:${snapshot.params.hashCode()}:${snapshot.firmware?.sizeBytes}:$runtimeCrouching"
        if (!force && signature == patternViewerSignature) return
        patternViewerSignature = signature
        patternPreview = profile?.let {
            PatternPreviewBuilder.build(it, snapshot.params, patternViewerSeed, runtimeCrouching)
        }
    }

    private fun nextPatternSeed(seed: UInt): UInt = seed * 1_664_525u + 1_013_904_223u

    private fun drawPatternViewer(canvas: Canvas, width: Float) {
        ensurePatternPreview()
        var preview = patternPreview ?: return
        val parentView = parent as? View
        val top = parentView?.scrollY?.toFloat() ?: 0f
        val viewportHeight = parentView?.height?.toFloat()?.takeIf { it > 0f } ?: height.toFloat()
        val viewport = RectF(0f, top, width, top + viewportHeight)
        paint.color = PATTERN_OVERLAY
        canvas.drawRect(viewport, paint)
        hitTargets += viewport to Action.ClosePatternViewer

        val margin = dp(10f)
        val modal = RectF(margin, top + margin, width - margin, top + viewportHeight - margin)
        paint.color = BACKGROUND
        canvas.drawRoundRect(modal, dp(10f), dp(10f), paint)
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = dp(1f)
        paint.color = BORDER
        canvas.drawRoundRect(modal, dp(10f), dp(10f), paint)
        paint.style = Paint.Style.FILL

        val now = SystemClock.uptimeMillis()
        var elapsedMs = if (patternViewerRunning) {
            (now - patternViewerCycleStarted).toFloat()
        } else patternViewerPausedMs
        if (patternViewerRunning && elapsedMs >= preview.durationMs + 850f) {
            patternViewerSeed = nextPatternSeed(patternViewerSeed)
            patternViewerCycle += 1
            patternViewerCycleStarted = now
            patternViewerPausedMs = 0f
            ensurePatternPreview(force = true)
            preview = patternPreview ?: return
            elapsedMs = 0f
        }
        val activeMs = elapsedMs.coerceAtMost(preview.durationMs)
        val visibleShots = preview.randomized.shots.count { it.elapsedMs <= activeMs }

        val left = modal.left + dp(12f)
        val right = modal.right - dp(12f)
        text(canvas, preview.profileLabel, left, modal.top + dp(27f), 17f, TEXT, true)
        text(
            canvas,
            "${preview.randomized.shots.size} SHOTS · ${preview.shotPeriodMs.toInt()} MS · CYCLE ${patternViewerCycle.toString().padStart(2, '0')}",
            left,
            modal.top + dp(46f),
            8f,
            MUTED,
            true,
        )
        button(
            canvas,
            RectF(right - dp(34f), modal.top + dp(10f), right, modal.top + dp(38f)),
            "×",
            Action.ClosePatternViewer,
        )
        val controlsY = modal.top + dp(58f)
        button(
            canvas,
            RectF(left, controlsY, left + dp(92f), controlsY + dp(30f)),
            if (patternViewerRunning) "PAUSE" else "CONTINUE",
            Action.TogglePatternViewer,
            patternViewerRunning,
        )
        button(
            canvas,
            RectF(left + dp(98f), controlsY, left + dp(218f), controlsY + dp(30f)),
            "NEW SPREAD",
            Action.ReseedPatternViewer,
        )

        val laneTop = controlsY + dp(42f)
        val laneBottom = modal.bottom - dp(38f)
        val gap = dp(7f)
        val laneWidth = (right - left - gap) / 2f
        val bounds = previewBounds(preview)
        drawPatternLane(
            canvas,
            RectF(left, laneTop, left + laneWidth, laneBottom),
            "VANILLA",
            preview.vanilla,
            activeMs,
            bounds,
            PATTERN_VANILLA,
        )
        drawPatternLane(
            canvas,
            RectF(left + laneWidth + gap, laneTop, right, laneBottom),
            "RANDOM + WIND",
            preview.randomized,
            activeMs,
            bounds,
            PATTERN_RANDOM,
        )
        text(
            canvas,
            "SHOT ${visibleShots.toString().padStart(2, '0')}/${preview.randomized.shots.size.toString().padStart(2, '0')}",
            left,
            modal.bottom - dp(14f),
            9f,
            ACCENT,
            true,
        )
        text(
            canvas,
            "SAME DURATION · ${String.format(Locale.US, "%.2f", preview.durationMs / 1000f)} S",
            right,
            modal.bottom - dp(14f),
            8f,
            MUTED,
            true,
            Paint.Align.RIGHT,
        )
        if (patternViewerRunning) postInvalidateOnAnimation()
    }

    private fun previewBounds(preview: PatternPreviewModel): PreviewBounds {
        val endY = preview.vanilla.samples.lastOrNull()?.y ?: 0f
        val verticalSign = if (endY >= 0f) 1f else -1f
        var minX = 0f
        var maxX = 0f
        var minY = 0f
        var maxY = 1f
        (preview.vanilla.samples + preview.randomized.samples).forEach { sample ->
            minX = minOf(minX, sample.x)
            maxX = maxOf(maxX, sample.x)
            val y = sample.y * verticalSign
            minY = minOf(minY, y)
            maxY = maxOf(maxY, y)
        }
        if (maxX - minX < 1f) {
            minX -= 0.5f
            maxX += 0.5f
        }
        if (maxY - minY < 1f) {
            minY -= 0.5f
            maxY += 0.5f
        }
        return PreviewBounds(minX, maxX, minY, maxY, verticalSign)
    }

    private fun drawPatternLane(
        canvas: Canvas,
        bounds: RectF,
        title: String,
        track: PatternPreviewTrack,
        activeMs: Float,
        previewBounds: PreviewBounds,
        color: Int,
    ) {
        paint.color = SURFACE
        canvas.drawRoundRect(bounds, dp(8f), dp(8f), paint)
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = dp(1f)
        paint.color = BORDER
        canvas.drawRoundRect(bounds, dp(8f), dp(8f), paint)
        paint.style = Paint.Style.FILL
        paint.color = color
        canvas.drawCircle(bounds.left + dp(11f), bounds.top + dp(17f), dp(3.5f), paint)
        text(canvas, title, bounds.left + dp(19f), bounds.top + dp(20f), 8f, TEXT, true)

        val plot = RectF(
            bounds.left + dp(7f),
            bounds.top + dp(30f),
            bounds.right - dp(7f),
            bounds.bottom - dp(7f),
        )
        paint.color = SURFACE_RAISED
        canvas.drawRoundRect(plot, dp(6f), dp(6f), paint)
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = dp(0.65f)
        paint.color = PATTERN_GRID
        repeat(8) { index ->
            val y = plot.top + plot.height() * (index + 1) / 9f
            canvas.drawLine(plot.left, y, plot.right, y, paint)
        }
        repeat(4) { index ->
            val x = plot.left + plot.width() * (index + 1) / 5f
            canvas.drawLine(x, plot.top, x, plot.bottom, paint)
        }
        paint.style = Paint.Style.FILL

        fun map(sample: PatternPreviewSample): Pair<Float, Float> {
            val inner = RectF(plot).apply { inset(dp(10f), dp(10f)) }
            val x = inner.left + inner.width() *
                ((sample.x - previewBounds.minX) / (previewBounds.maxX - previewBounds.minX))
            val normalizedY = sample.y * previewBounds.verticalSign
            val y = inner.top + inner.height() *
                ((normalizedY - previewBounds.minY) / (previewBounds.maxY - previewBounds.minY))
            return Pair(x, y)
        }

        val visible = track.samples.takeWhile { it.elapsedMs <= activeMs }.toMutableList()
        track.samples.firstOrNull { it.elapsedMs > activeMs }?.let { next ->
            visible.lastOrNull()?.let { previous ->
                val span = maxOf(0.001f, next.elapsedMs - previous.elapsedMs)
                val factor = ((activeMs - previous.elapsedMs) / span).coerceIn(0f, 1f)
                visible += PatternPreviewSample(
                    previous.x + (next.x - previous.x) * factor,
                    previous.y + (next.y - previous.y) * factor,
                    activeMs,
                )
            }
        }
        if (visible.size >= 2) {
            val path = Path()
            visible.forEachIndexed { index, sample ->
                val point = map(sample)
                if (index == 0) path.moveTo(point.first, point.second)
                else path.lineTo(point.first, point.second)
            }
            paint.style = Paint.Style.STROKE
            paint.strokeCap = Paint.Cap.ROUND
            paint.strokeJoin = Paint.Join.ROUND
            paint.strokeWidth = dp(6f)
            paint.color = color.withAlpha(44)
            canvas.drawPath(path, paint)
            paint.strokeWidth = dp(1.7f)
            paint.color = color
            canvas.drawPath(path, paint)
            paint.style = Paint.Style.FILL
            paint.strokeCap = Paint.Cap.BUTT
        }
        track.shots.filter { it.elapsedMs <= activeMs }.forEach { shot ->
            val point = map(shot)
            paint.color = color
            canvas.drawCircle(point.first, point.second, dp(2.5f), paint)
            paint.style = Paint.Style.STROKE
            paint.strokeWidth = dp(0.8f)
            paint.color = TEXT
            canvas.drawCircle(point.first, point.second, dp(3.2f), paint)
            paint.style = Paint.Style.FILL
        }
    }

    private fun Int.withAlpha(alpha: Int): Int = (this and 0x00FFFFFF) or (alpha.coerceIn(0, 255) shl 24)

    private fun bindingButton(canvas: Canvas, x: Float, y: Float, width: Float, key: String, title: String) {
        val value = snapshot.params[key]
        button(
            canvas,
            RectF(x, y + dp(3f), x + width, y + dp(31f)),
            value ?: "—",
            value?.let { Action.SetParam(key, title, it) },
            false,
        )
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

    private fun drawApex(canvas: Canvas, width: Float, padding: Float) {
        val cardWidth = width - padding * 2f
        var y = dp(150f)
        y = connectionCard(canvas, padding, y, cardWidth) + dp(10f)
        val liveHeight = dp(174f)
        card(canvas, padding, y, cardWidth, liveHeight)
        sectionTitle(canvas, "APEX LIVE STATE", padding + dp(14f), y + dp(25f))
        val live = snapshot.apexRuntime
        text(canvas, "PHASE", padding + dp(14f), y + dp(58f), 9f, MUTED, true)
        text(canvas, live?.phase?.toString() ?: "-", padding + dp(14f), y + dp(80f), 15f, TEXT, true)
        text(canvas, "JITTER", padding + cardWidth / 3f, y + dp(58f), 9f, MUTED, true)
        text(canvas, if (live?.jitterActive == true) "ON" else "OFF", padding + cardWidth / 3f, y + dp(80f), 15f, if (live?.jitterActive == true) GREEN else TEXT, true)
        text(canvas, "ARMOR", padding + cardWidth * 2f / 3f, y + dp(58f), 9f, MUTED, true)
        text(canvas, if (live?.armorArmed == true) "ARMED" else "READY", padding + cardWidth * 2f / 3f, y + dp(80f), 15f, if (live?.armorArmed == true) ACCENT else TEXT, true)
        text(canvas, "Controller reports action state directly", padding + dp(14f), y + dp(118f), 11f, MUTED, false)
        text(canvas, if (live?.keysReleased == false) "GENERATED KEYS ACTIVE" else "KEYS RELEASED", padding + dp(14f), y + dp(145f), 11f, if (live?.keysReleased == false) ACCENT else GREEN, true)
        y += liveHeight + dp(10f)

        val compactRows = 16
        val settingRows = 1
        val actionsHeight = dp(72f + compactRows * 38f + settingRows * 42f)
        card(canvas, padding, y, cardWidth, actionsHeight)
        sectionTitle(canvas, "APEX ACTIONS", padding + dp(14f), y + dp(25f))
        text(canvas, "Controller-owned action switches and physical bindings", padding + dp(14f), y + dp(47f), 10f, MUTED, false)
        var row = y + dp(58f)
        val resolution = snapshot.params["c1.f22"]
        text(canvas, "Resolution", padding + dp(14f), row + dp(22f), 12f, TEXT, false)
        button(
            canvas,
            RectF(padding + cardWidth - dp(190f), row + dp(4f), padding + cardWidth - dp(12f), row + dp(34f)),
            resolution ?: "—",
            resolution?.let {
                Action.ChooseParam("c1.f22", "Resolution", it, listOf("1920x1080", "2560x1440"))
            },
        )
        row += dp(38f)
        for ((key, label) in listOf(
            "c1.f06" to "E action",
            "c1.f07" to "Jitter",
            "c1.f08" to "Armor change",
            "c1.f09" to "Movement sequence",
            "c1.f10" to "Superglide",
            "c1.f11" to "Quick rope",
        )) {
            activeCheckboxRow(canvas, padding, row, label, key)
            row += dp(38f)
        }
        settingRow(canvas, padding, row, cardWidth, "Armor idle window (ms)", "c1.f21", 1.0)
        row += dp(42f)
        for ((key, label) in listOf(
            "c1.f12" to "Aerial action",
            "c1.f13" to "Quick pickup",
            "c1.f14" to "Jitter toggle",
            "c1.f15" to "Armor arm",
            "c1.f16" to "Left shift",
            "c1.f17" to "Interact",
            "c1.f18" to "Jump",
            "c1.f19" to "Move",
            "c1.f20" to "Wheel action",
        )) {
            activeBindingRow(canvas, padding, row, cardWidth, label, key, label)
            row += dp(38f)
        }
    }

    private fun drawConsole(canvas: Canvas, width: Float, padding: Float) {
        val cardWidth = width - padding * 2f
        val y = dp(150f)
        
        val filters = ConsoleViewFilter.values()
        val visible = consoleEntries.filter { entry ->
            when (consoleFilter) {
                ConsoleViewFilter.ALL -> true
                ConsoleViewFilter.TX -> entry.kind == SessionConsoleKind.TX
                ConsoleViewFilter.RX -> entry.kind == SessionConsoleKind.RX
                ConsoleViewFilter.INFO -> entry.kind == SessionConsoleKind.INFO
                ConsoleViewFilter.WARN -> entry.kind == SessionConsoleKind.WARN
                ConsoleViewFilter.ERRORS -> entry.kind == SessionConsoleKind.ERROR
            }
        }.takeLast(40)

        val textPaint = android.text.TextPaint(paint).apply {
            typeface = Typeface.DEFAULT
            textSize = dp(8f)
            textAlign = Paint.Align.LEFT
        }
        val maxTextWidth = (cardWidth - dp(28f)).toInt()
        val layouts = visible.map { entry ->
            val seconds = entry.elapsedMillis / 1000
            val millis = entry.elapsedMillis % 1000
            val prefix = String.format(Locale.US, "%02d:%02d.%03d %04d", seconds / 60, seconds % 60, millis, entry.sequence)
            val fullText = "$prefix  ${entry.kind.name}  ${entry.text}"
            
            val layout = if (android.os.Build.VERSION.SDK_INT >= android.os.Build.VERSION_CODES.M) {
                android.text.StaticLayout.Builder.obtain(fullText, 0, fullText.length, textPaint, maxTextWidth)
                    .setAlignment(android.text.Layout.Alignment.ALIGN_NORMAL)
                    .setLineSpacing(0f, 1f)
                    .setIncludePad(false)
                    .build()
            } else {
                @Suppress("DEPRECATION")
                android.text.StaticLayout(fullText, textPaint, maxTextWidth, android.text.Layout.Alignment.ALIGN_NORMAL, 1f, 0f, false)
            }
            Pair(entry, layout)
        }
        
        val contentHeight = layouts.sumOf { it.second.height.toInt() + dp(6f).toInt() }
        val cardHeight = maxOf(dp(760f), dp(138f) + contentHeight.toFloat())

        card(canvas, padding, y, cardWidth, cardHeight)
        sectionTitle(canvas, "DEVICE CONSOLE", padding + dp(14f), y + dp(25f))
        text(canvas, "${consoleEntries.size} session entries", padding + dp(14f), y + dp(50f), 11f, MUTED, false)
        button(canvas, RectF(padding + cardWidth - dp(105f), y + dp(14f), padding + cardWidth - dp(12f), y + dp(44f)), "CLEAR", Action.ClearConsole)
        val gap = dp(3f)
        val filterWidth = (cardWidth - dp(28f) - gap * (filters.size - 1)) / filters.size
        filters.forEachIndexed { index, filter ->
            val left = padding + dp(14f) + index * (filterWidth + gap)
            button(canvas, RectF(left, y + dp(62f), left + filterWidth, y + dp(90f)), filter.name,
                Action.ConsoleFilter(filter), consoleFilter == filter)
        }
        
        var rowY = y + dp(118f)
        layouts.forEach { (entry, layout) ->
            val color = when (entry.kind) {
                SessionConsoleKind.ERROR -> ERROR
                SessionConsoleKind.WARN -> 0xFFF4C460.toInt()
                SessionConsoleKind.TX -> ACCENT
                SessionConsoleKind.RX -> GREEN
                SessionConsoleKind.INFO -> TEXT
            }
            textPaint.color = color
            canvas.save()
            canvas.translate(padding + dp(14f), rowY)
            layout.draw(canvas)
            canvas.restore()
            rowY += layout.height + dp(6f)
        }
    }

    private fun drawSettings(canvas: Canvas, width: Float, padding: Float) {
        val cardWidth = width - padding * 2f
        var y = dp(150f)
        card(canvas, padding, y, cardWidth, dp(238f))
        sectionTitle(canvas, "CONNECTION", padding + dp(14f), y + dp(25f))
        text(canvas, "Choose one controller transport", padding + dp(14f), y + dp(50f), 11f, MUTED, false)
        button(canvas, RectF(padding + dp(14f), y + dp(70f), padding + cardWidth / 2f - dp(6f), y + dp(108f)), "USB / CH343", Action.Connection(BleConnectionMode.USB), connectionMode == BleConnectionMode.USB)
        button(canvas, RectF(padding + cardWidth / 2f + dp(6f), y + dp(70f), padding + cardWidth - dp(14f), y + dp(108f)), "BLUETOOTH LE", Action.Connection(BleConnectionMode.BLE), connectionMode == BleConnectionMode.BLE)
        val status = if (connectionMode == BleConnectionMode.BLE) bleState.status else "Direct USB serial control"
        text(canvas, status.take(86), padding + dp(14f), y + dp(137f), 10f, if (bleState.connected) GREEN else MUTED, false)
        text(canvas, "Hold controller BOOT for 2 seconds to authorize pairing.", padding + dp(14f), y + dp(158f), 9f, TEXT, false)
        text(canvas, "PAIR scans the 60-second Secure Connections window.", padding + dp(14f), y + dp(174f), 9f, MUTED, false)
        if (connectionMode == BleConnectionMode.BLE) {
            if (bleState.connected) {
                button(canvas, RectF(padding + dp(14f), y + dp(192f), padding + cardWidth / 2f - dp(6f), y + dp(224f)), "PAIR", Action.PairBle)
                button(canvas, RectF(padding + cardWidth / 2f + dp(6f), y + dp(192f), padding + cardWidth - dp(14f), y + dp(224f)), "FORGET OWNER", Action.ForgetBleOwner)
            } else {
                button(canvas, RectF(padding + dp(14f), y + dp(192f), padding + cardWidth - dp(14f), y + dp(224f)), "PAIR", Action.PairBle)
            }
        }
        y += dp(248f)
        card(canvas, padding, y, cardWidth, dp(286f))
        sectionTitle(canvas, "INPUT SETTINGS", padding + dp(14f), y + dp(25f))
        text(canvas, "Output mode is stored and confirmed by ESP32-S3", padding + dp(14f), y + dp(50f), 11f, MUTED, false)
        button(canvas, RectF(padding + dp(14f), y + dp(72f), padding + cardWidth / 2f - dp(6f), y + dp(110f)), "MOUSE", Action.InputMode(ControllerInputMode.MOUSE), snapshot.inputMode == ControllerInputMode.MOUSE)
        button(canvas, RectF(padding + cardWidth / 2f + dp(6f), y + dp(72f), padding + cardWidth - dp(14f), y + dp(110f)), "JOYSTICK", Action.InputMode(ControllerInputMode.JOYSTICK), snapshot.inputMode == ControllerInputMode.JOYSTICK)
        text(canvas, "Keyboard interface: enumerated and controller-managed", padding + dp(14f), y + dp(142f), 10f, TEXT, false)
        text(canvas, "Physical mappings are stored and confirmed by ESP32-S3", padding + dp(14f), y + dp(166f), 10f, MUTED, false)
        button(
            canvas,
            RectF(padding + dp(14f), y + dp(180f), padding + cardWidth - dp(14f), y + dp(214f)),
            "OPEN GAMEPAD BINDINGS",
            Action.OpenGamepadBinder,
        )
        text(canvas, "Physical controller toggle", padding + dp(14f), y + dp(244f), 11f, TEXT, false)
        val toggleBounds = RectF(padding + cardWidth - dp(158f), y + dp(224f), padding + cardWidth - dp(14f), y + dp(256f))
        segmentedToggleRow(
            canvas,
            toggleBounds,
            "joystick_enabled",
            "ENABLE",
            "DISABLE"
        )
        text(canvas, "Briefly reconnects USB HID while Windows removes/restores XInput", padding + dp(14f), y + dp(274f), 9f, MUTED, false)
    }

    private fun segmentedToggleRow(canvas: Canvas, bounds: RectF, key: String, trueLabel: String, falseLabel: String) {
        val enabled = boolParam(key)
        val leftBounds = RectF(bounds.left, bounds.top, bounds.centerX(), bounds.bottom)
        val rightBounds = RectF(bounds.centerX(), bounds.top, bounds.right, bounds.bottom)
        
        // Background
        paint.color = SURFACE_RAISED
        paint.style = Paint.Style.FILL
        canvas.drawRoundRect(bounds, dp(6f), dp(6f), paint)
        
        // Active highlight
        paint.color = SELECTED
        if (enabled) {
            canvas.drawRoundRect(RectF(leftBounds.left, leftBounds.top, leftBounds.right, leftBounds.bottom), dp(6f), dp(6f), paint)
        } else {
            canvas.drawRoundRect(RectF(rightBounds.left, rightBounds.top, rightBounds.right, rightBounds.bottom), dp(6f), dp(6f), paint)
        }
        
        // Border
        paint.color = BORDER
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = dp(1f)
        canvas.drawRoundRect(bounds, dp(6f), dp(6f), paint)
        canvas.drawLine(bounds.centerX(), bounds.top, bounds.centerX(), bounds.bottom, paint)
        
        // Text
        paint.style = Paint.Style.FILL
        text(canvas, trueLabel, leftBounds.centerX(), leftBounds.centerY() + dp(4f), 11f, if (enabled) TEXT else MUTED, true, Paint.Align.CENTER)
        text(canvas, falseLabel, rightBounds.centerX(), rightBounds.centerY() + dp(4f), 11f, if (!enabled) TEXT else MUTED, true, Paint.Align.CENTER)
        
        hitTargets += leftBounds to Action.SetBooleanParam(key, true)
        hitTargets += rightBounds to Action.SetBooleanParam(key, false)
    }

    private fun drawPresets(canvas: Canvas, width: Float, padding: Float) {
        val cardWidth = width - padding * 2f
        val y = dp(150f)
        val presets = snapshot.archive?.presets.orEmpty().toSortedMap()
        val presetCardHeightDp = maxOf(190f, 128f + presets.size * 94f)
        card(canvas, padding, y, cardWidth, dp(presetCardHeightDp))
        sectionTitle(canvas, "SAVED PRESETS", padding + dp(14f), y + dp(25f))
        text(canvas, "Stored in the controller archive; the phone keeps no copy", padding + dp(14f), y + dp(50f), 11f, MUTED, false)
        button(canvas, RectF(padding + dp(14f), y + dp(66f), padding + cardWidth - dp(14f), y + dp(103f)), "SAVE CURRENT ON ESP32", Action.CreatePreset)
        if (presets.isEmpty()) {
            text(canvas, "No presets stored for this game", padding + dp(14f), y + dp(145f), 12f, MUTED, false)
        } else {
            presets.values.forEachIndexed { index, preset ->
                val row = y + dp(118f + index * 94f)
                text(canvas, preset.name, padding + dp(14f), row + dp(18f), 13f, TEXT, true)
                text(
                    canvas,
                    "SENS ${preset.sensitivity}  ·  ADS ${preset.adsSensitivity}  ·  FOV ${preset.fov}  ·  ${preset.delayMs} ms",
                    padding + dp(14f),
                    row + dp(40f),
                    10f,
                    MUTED,
                    false,
                )
                val actionWidth = (cardWidth - dp(36f)) / 3f
                button(canvas, RectF(padding + dp(14f), row + dp(49f), padding + dp(14f) + actionWidth, row + dp(81f)), "APPLY", Action.ApplyPreset(preset.name))
                button(canvas, RectF(padding + dp(18f) + actionWidth, row + dp(49f), padding + dp(18f) + actionWidth * 2f, row + dp(81f)), "RENAME", Action.RenamePreset(preset.name))
                button(canvas, RectF(padding + dp(22f) + actionWidth * 2f, row + dp(49f), padding + cardWidth - dp(14f), row + dp(81f)), "DELETE", Action.DeletePreset(preset.name))
            }
        }

        val methodY = y + dp(presetCardHeightDp + 10f)
        val packs = snapshot.methodPacks.toSortedMap()
        val methodCardHeightDp = maxOf(190f, 128f + packs.size * 94f)
        card(canvas, padding, methodY, cardWidth, dp(methodCardHeightDp))
        sectionTitle(canvas, "METHOD PACKS", padding + dp(14f), methodY + dp(25f))
        text(canvas, "Desktop-compatible encrypted vault stored on ESP32", padding + dp(14f), methodY + dp(50f), 11f, MUTED, false)
        button(canvas, RectF(padding + dp(14f), methodY + dp(66f), padding + cardWidth / 2f - dp(6f), methodY + dp(103f)), "IMPORT FILES", Action.ImportMethodFiles)
        button(canvas, RectF(padding + cardWidth / 2f + dp(6f), methodY + dp(66f), padding + cardWidth - dp(14f), methodY + dp(103f)), "IMPORT FOLDER", Action.ImportMethodFolder)
        if (packs.isEmpty()) {
            text(canvas, "No method packs stored for this game", padding + dp(14f), methodY + dp(145f), 12f, MUTED, false)
        } else {
            packs.entries.forEachIndexed { index, (packName, methods) ->
                val row = methodY + dp(118f + index * 94f)
                text(canvas, packName, padding + dp(14f), row + dp(18f), 13f, TEXT, true)
                text(canvas, methods.joinToString(", ").take(68), padding + dp(14f), row + dp(40f), 10f, MUTED, false)
                button(canvas, RectF(padding + dp(14f), row + dp(49f), padding + cardWidth * 0.62f, row + dp(81f)), "EXPORT JSON", Action.ExportMethodPack(packName))
                button(canvas, RectF(padding + cardWidth * 0.65f, row + dp(49f), padding + cardWidth - dp(14f), row + dp(81f)), "DELETE", Action.DeleteMethodPack(packName))
            }
        }
    }

    private fun drawFirmware(canvas: Canvas, width: Float, padding: Float) {
        val cardWidth = width - padding * 2f
        val y = dp(150f)
        val firmware = snapshot.firmware
        val profiles = firmware?.profiles.orEmpty()
        val cardHeightDp = maxOf(300f, 177f + profiles.size * 25f)
        val buttonTopDp = maxOf(220f, 125f + profiles.size * 25f)
        card(canvas, padding, y, cardWidth, dp(cardHeightDp))
        sectionTitle(canvas, "PROFILE FIRMWARE", padding + dp(14f), y + dp(25f))
        text(canvas, "Validated PMFW package owned by the controller", padding + dp(14f), y + dp(50f), 11f, MUTED, false)
        text(canvas, firmware?.let { "${it.profiles.size} profiles · ${it.sizeBytes} bytes" } ?: "No PMFW package loaded", padding + dp(14f), y + dp(90f), 14f, TEXT, true)
        profiles.forEachIndexed { index, profile ->
            text(canvas, "${profile.label} · ${profile.shots} shots · ${profile.patternPoints} points", padding + dp(14f), y + dp(120f + index * 25f), 11f, TEXT, false)
        }
        val buttonTop = y + dp(buttonTopDp)
        val buttonWidth = (cardWidth - dp(36f)) / 3f
        button(canvas, RectF(padding + dp(14f), buttonTop, padding + dp(14f) + buttonWidth, buttonTop + dp(37f)), "IMPORT .PMFW", Action.ImportFirmware)
        button(canvas, RectF(padding + dp(18f) + buttonWidth, buttonTop, padding + dp(18f) + buttonWidth * 2f, buttonTop + dp(37f)), "UPLOAD", Action.UploadFirmware)
        button(canvas, RectF(padding + dp(22f) + buttonWidth * 2f, buttonTop, padding + cardWidth - dp(14f), buttonTop + dp(37f)), "DOWNLOAD", Action.DownloadFirmware)
    }

    private fun drawTransferOverlay(canvas: Canvas, width: Float, transfer: com.periphmanager.android.state.DeviceTransfer) {
        val parentView = parent as? View
        val top = parentView?.scrollY?.toFloat() ?: 0f
        val viewportHeight = parentView?.height?.toFloat()?.takeIf { it > 0f } ?: height.toFloat()
        paint.color = 0xD9070B13.toInt()
        canvas.drawRect(0f, top, width, top + viewportHeight, paint)
        val margin = dp(28f)
        val modalTop = top + (viewportHeight - dp(190f)) / 2f
        card(canvas, margin, modalTop, width - margin * 2f, dp(190f))
        sectionTitle(canvas, "CONTROLLER OPERATION", margin + dp(18f), modalTop + dp(31f))
        text(canvas, transfer.title, margin + dp(18f), modalTop + dp(65f), 14f, TEXT, true)
        val bar = RectF(margin + dp(18f), modalTop + dp(91f), width - margin - dp(18f), modalTop + dp(111f))
        paint.color = SURFACE_RAISED
        canvas.drawRoundRect(bar, dp(10f), dp(10f), paint)
        if (transfer.fraction > 0f) {
            paint.color = ACCENT
            canvas.drawRoundRect(RectF(bar.left, bar.top, bar.left + bar.width() * transfer.fraction, bar.bottom), dp(10f), dp(10f), paint)
        }
        val detail = if (transfer.totalBytes > 0) {
            "${transfer.completedBytes.coerceAtMost(transfer.totalBytes)} / ${transfer.totalBytes} ${transfer.unitLabel} · ${(transfer.fraction * 100f).toInt()}%"
        } else "Waiting for ESP32"
        text(canvas, detail, margin + dp(18f), modalTop + dp(141f), 11f, MUTED, false)
        text(canvas, "Controls are locked until the operation finishes", margin + dp(18f), modalTop + dp(166f), 10f, MUTED, false)
    }

    private fun settingRow(canvas: Canvas, x: Float, top: Float, width: Float, label: String, key: String, amount: Double) {
        val value = snapshot.params[key] ?: "—"
        text(canvas, label, x + dp(14f), top + dp(21f), 13f, TEXT, false)
        if (key == "sensitivity" || key == "ads_sensitivity" || key == "fov" ||
            key == "humanizer_strength" || key == "hipfire_mult" ||
            key == "stp_crouch" || key == "stp_stand" || key == "c1.f21"
        ) {
            val controllerValue = snapshot.params[key]
            val displayValue = controllerValue?.let { displayParam(key) } ?: "—"
            button(
                canvas,
                RectF(x + width - dp(190f), top + dp(4f), x + width - dp(12f), top + dp(34f)),
                displayValue,
                controllerValue?.let { Action.SetParam(key, label, displayValue) },
                false,
            )
            return
        }
        button(canvas, RectF(x + width - dp(156f), top + dp(4f), x + width - dp(84f), top + dp(34f)), "−", Action.Adjust(key, -amount))
        button(canvas, RectF(x + width - dp(76f), top + dp(4f), x + width - dp(4f), top + dp(34f)), "+", Action.Adjust(key, amount))
    }

    private fun profiles(): List<FirmwareProfile> {
        val profileNames = runCatching {
            val raw = snapshot.params["profile_names"].orEmpty()
            if (raw.isBlank()) emptyMap() else buildMap {
                val obj = JSONObject(raw)
                obj.keys().forEach { key -> if (isSelectableProfile(key)) put(key, obj.optString(key).ifBlank { key }) }
            }
        }.getOrDefault(emptyMap())
        val firmwareProfiles = snapshot.firmware?.profiles.orEmpty()
            .filter { isSelectableProfile(it.id) }
            .map { profile -> profile.copy(label = profileNames[profile.id] ?: profile.label) }
        val fallbackIds = jsonArray(snapshot.params["profile_order"]).toMutableList().apply {
            snapshot.params["active_weapon"]?.takeIf { it.isNotBlank() }?.let { if (it !in this) add(it) }
            snapshot.params.keys.mapNotNull { key ->
                key.takeIf { it.startsWith("w_") }?.removePrefix("w_")?.substringBeforeLast('_')
            }.forEach { if (it !in this) add(it) }
        }
        // Once PMFW is present the controller package is authoritative. Do
        // not merge stale profile_order/profile_names entries from an older
        // session into the live picker.
        val fallbackProfiles = if (snapshot.firmware == null) {
            fallbackIds.filter(::isSelectableProfile).map { id ->
                FirmwareProfile(id, profileNames[id] ?: id.replace('_', ' '), false, 0, 1, 1, 100f, 1f)
            }
        } else emptyList()
        val byId = (firmwareProfiles + fallbackProfiles).distinctBy { it.id }.associateBy { it.id }
        val order = jsonArray(snapshot.params["profile_order"])
        return order.filter(::isSelectableProfile).mapNotNull { byId[it] } + byId.values.filter { isSelectableProfile(it.id) && it.id !in order }
    }

    private fun activeProfileId(): String {
        val candidate = snapshot.runtime?.activeProfile?.takeIf { it.isNotBlank() && isSelectableProfile(it) }
            ?: snapshot.params["active_weapon"]?.takeIf { it.isNotBlank() && isSelectableProfile(it) }
            ?: profiles().firstOrNull()?.id.orEmpty()
        return profiles().firstOrNull { sameProfile(it.id, candidate) }?.id ?: candidate
    }

    private fun isSelectableProfile(id: String): Boolean = id.isNotBlank()

    private fun profileOptions(profileId: String, field: String): List<String> = when (field) {
        "sight" -> moduleAvailability(profileId).sights
        "muzzle" -> moduleAvailability(profileId).muzzles
        "firemode" -> listOf("Burst (3)", "Semi-auto")
        else -> emptyList()
    }

    private fun profileFieldLabel(field: String): String = when (field) {
        "muzzle" -> "Muzzle"
        "firemode" -> "Fire mode"
        "burst" -> "Burst module"
        "gas" -> "Gas compression"
        "burst_delay" -> "Burst queue delay"
        "extmag" -> "Extended mags"
        "clicker" -> "Auto clicker"
        "hipfire" -> "Hip-fire scale"
        "bind" -> "Activation binding"
        else -> field.replaceFirstChar { it.uppercase() }
    }

    private fun defaultProfileValue(field: String): String = when (field) {
        "sight" -> "None"
        "muzzle" -> "None"
        "firemode" -> "Burst (3)"
        "bind" -> "Unbound"
        "hipfire" -> "1.00"
        "burst_delay" -> "1.43"
        else -> "0"
    }

    private fun moduleAvailability(profileId: String): ModuleAvailability {
        snapshot.firmware?.profiles?.firstOrNull { sameProfile(it.id, profileId) }?.let {
            return moduleAvailabilityFromCapabilities(
                RustModuleCompatibility.restrict(it.id, it.capabilities),
            )
        }

        // Unknown profiles are intentionally conservative: only the persisted
        // "None" values remain selectable until the controller supplies a
        // validated capability set.
        return ModuleAvailability(listOf("None"), listOf("None"), false, false, false)
    }

    private fun moduleAvailabilityFromCapabilities(capabilities: Int): ModuleAvailability {
        val sights = buildList {
            val scopeCapabilities = CAP_SMALL_SCOPE or CAP_X8_SCOPE or CAP_X16_SCOPE
            if (capabilities and (CAP_HOLOSIGHT or CAP_SIMPLE_SIGHT or scopeCapabilities or CAP_HANDMADE_SIGHT) != 0) add("None")
            if (capabilities and CAP_HOLOSIGHT != 0) add("Holosight")
            if (capabilities and (CAP_SIMPLE_SIGHT or CAP_HANDMADE_SIGHT) != 0) add("Handmade Sight")
            if (capabilities and scopeCapabilities != 0) {
                add("X8 Scope")
                add("X16 Scope")
            }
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
        left.replace("_", "").replace("-", "").replace(" ", "")
            .equals(right.replace("_", "").replace("-", "").replace(" ", ""), ignoreCase = true)

    private fun profileModuleValue(profileId: String, field: String): String {
        val keyBase = "w_${profileId.replace(' ', '_')}"
        return when (field) {
            "silencer" -> if (snapshot.params["${keyBase}_muzzle"].isSilencerValue()) "1" else "0"
            "muzzle_boost" -> if (snapshot.params["${keyBase}_muzzle"].equals("Muzzle Boost", true)) "1" else "0"
            "burst_delay" -> snapshot.params["${keyBase}_burst_delay"] ?: defaultProfileValue(field)
            "sight" -> {
                val sight = canonicalSight(snapshot.params["${keyBase}_sight"] ?: defaultProfileValue(field))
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

    private fun canonicalSight(value: String): String = when (value.lowercase()) {
        "simple sight", "simple handmade sight", "handmade" -> "Handmade Sight"
        "small scope", "8x zoom scope", "variable zoom scope" -> "X8 Scope"
        else -> value
    }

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

    private fun checkbox(canvas: Canvas, x: Float, y: Float, checked: Boolean, action: Action?) {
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
        if (action != null) {
            hitTargets += RectF(x - dp(5f), y - dp(5f), x + dp(21f), y + dp(21f)) to action
        }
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
        if (snapshot.transfer != null) return true
        if (gamepadBinder.open) {
            parent?.requestDisallowInterceptTouchEvent(true)
            if (event.action == MotionEvent.ACTION_UP) {
                gamepadRenderer.tapAt(event.x, event.y)?.let(::handleGamepadTap)
                performClick()
            }
            return true
        }
        if (event.action != MotionEvent.ACTION_UP) return true
        val target = hitTargets.asReversed().firstOrNull { it.first.contains(event.x, event.y) }
        target?.second?.let { action ->
            when (action) {
                Action.OpenPatternViewer -> {
                    openPatternViewer()
                    performClick()
                    return true
                }
                Action.ClosePatternViewer -> {
                    patternViewerOpen = false
                    invalidate()
                    performClick()
                    return true
                }
                Action.TogglePatternViewer -> {
                    if (patternViewerRunning) {
                        patternViewerPausedMs = (SystemClock.uptimeMillis() - patternViewerCycleStarted).toFloat()
                        patternViewerRunning = false
                    } else {
                        patternViewerCycleStarted = SystemClock.uptimeMillis() - patternViewerPausedMs.toLong()
                        patternViewerRunning = true
                    }
                    postInvalidateOnAnimation()
                    performClick()
                    return true
                }
                Action.ReseedPatternViewer -> {
                    patternViewerSeed = nextPatternSeed(patternViewerSeed)
                    patternViewerCycle += 1
                    patternViewerCycleStarted = SystemClock.uptimeMillis()
                    patternViewerPausedMs = 0f
                    ensurePatternPreview(force = true)
                    postInvalidateOnAnimation()
                    performClick()
                    return true
                }
                else -> Unit
            }
            if (action == Action.OpenGamepadBinder) {
                openGamepadBinder()
                onAction?.invoke(action)
                if (!gamepadBinder.fresh) {
                    onAction?.invoke(Action.Gamepad(GamepadBinderExternalAction.Refresh))
                }
                performClick()
                return true
            }
            if (action is Action.Tab) {
                page = action.page
                requestLayout()
                invalidate()
            }
            if (action is Action.Context) {
                page = Page.CONTROL
                requestLayout()
                invalidate()
            }
            if (action is Action.ConsoleFilter) {
                consoleFilter = action.filter
                invalidate()
            }
            onAction?.invoke(action)
            performClick()
        }
        return true
    }

    private fun handleGamepadTap(tap: GamepadBinderTap) {
        try {
            val action = when (tap) {
                GamepadBinderTap.Close -> gamepadBinder.close()
                is GamepadBinderTap.Mode -> {
                    gamepadBinder.setMode(tap.mode)
                    null
                }
                is GamepadBinderTap.Select -> {
                    gamepadBinder.select(tap.target)
                    null
                }
                GamepadBinderTap.BeginCapture -> gamepadBinder.beginCapture()
                GamepadBinderTap.UseMouseLook -> gamepadBinder.useMouseLook()
                is GamepadBinderTap.AdjustSensitivity -> gamepadBinder.adjustMouseSensitivity(tap.delta)
                GamepadBinderTap.CancelCapture -> gamepadBinder.cancelCapture()
                GamepadBinderTap.ApplyCandidate -> gamepadBinder.applyCandidate()
                GamepadBinderTap.DiscardCandidate -> {
                    gamepadBinder.discardCandidate()
                    null
                }
                is GamepadBinderTap.Remove -> gamepadBinder.remove(tap.source)
                GamepadBinderTap.ClearSelected -> gamepadBinder.clearSelected()
                GamepadBinderTap.ResetDefaults -> gamepadBinder.resetDefaults()
                GamepadBinderTap.Refresh -> GamepadBinderExternalAction.Refresh
                GamepadBinderTap.StartMapAll -> {
                    gamepadBinder.startMapAll(gamepadGeometry)
                    null
                }
                GamepadBinderTap.MapAllBack -> {
                    gamepadBinder.mapAllBack()
                    null
                }
                GamepadBinderTap.MapAllSkip -> {
                    gamepadBinder.mapAllSkip()
                    null
                }
                GamepadBinderTap.CancelMapAll -> {
                    gamepadBinder.cancelMapAll()
                    null
                }
            }
            action?.let { onAction?.invoke(Action.Gamepad(it)) }
        } catch (error: Exception) {
            gamepadBinder.showError(error.message ?: "Unable to change gamepad mapping")
        }
        postInvalidateOnAnimation()
    }

    override fun performClick(): Boolean {
        super.performClick()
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
        private const val PATTERN_VANILLA = 0xFF38BEFF.toInt()
        private const val PATTERN_RANDOM = 0xFFFF68AA.toInt()
        private const val PATTERN_GRID = 0x452E4A6E
        private const val PATTERN_OVERLAY = 0xE8070B13.toInt()
    }
}
