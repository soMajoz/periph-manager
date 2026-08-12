package com.periphmanager.android.ui

import android.content.res.AssetManager
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.graphics.Typeface
import com.periphmanager.android.state.GamepadSourceId
import com.periphmanager.android.state.GamepadTargetId
import com.periphmanager.android.state.sourceLabel
import com.periphmanager.android.state.targetLabel

data class GamepadBinderLayout(
    val viewport: RectF,
    val artRegion: RectF,
    val artRect: RectF,
    val bottomSheet: RectF,
    val targetHitRects: Map<Int, RectF>,
    val selectedLayer: String?,
    val leaderLineCount: Int = 0,
    val horizontalOverflow: Boolean = false,
)

sealed interface GamepadBinderTap {
    data object Close : GamepadBinderTap
    data class Mode(val mode: GamepadBinderMode) : GamepadBinderTap
    data class Select(val target: GamepadTargetId) : GamepadBinderTap
    data object BeginCapture : GamepadBinderTap
    data object UseMouseLook : GamepadBinderTap
    data class AdjustSensitivity(val delta: Int) : GamepadBinderTap
    data object CancelCapture : GamepadBinderTap
    data object ApplyCandidate : GamepadBinderTap
    data object DiscardCandidate : GamepadBinderTap
    data class Remove(val source: GamepadSourceId) : GamepadBinderTap
    data object ClearSelected : GamepadBinderTap
    data object ResetDefaults : GamepadBinderTap
    data object Refresh : GamepadBinderTap
    data object StartMapAll : GamepadBinderTap
    data object MapAllBack : GamepadBinderTap
    data object MapAllSkip : GamepadBinderTap
    data object CancelMapAll : GamepadBinderTap
}

class GamepadBinderRenderer(
    private val assets: AssetManager,
    private val density: Float,
) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private var base: Bitmap? = null
    private val layers = mutableMapOf<String, Bitmap>()
    private val tapRegions = mutableListOf<Pair<RectF, GamepadBinderTap>>()

    fun render(
        canvas: Canvas,
        viewport: RectF,
        state: GamepadBinderState,
        geometry: GamepadGeometry,
    ): GamepadBinderLayout {
        tapRegions.clear()
        paint.style = Paint.Style.FILL
        paint.color = BACKGROUND
        canvas.drawRect(viewport, paint)

        val margin = dp(12f)
        val headerHeight = dp(48f)
        val sheetHeight = minOf(dp(270f), viewport.height() * 0.46f)
        val sheet = RectF(
            viewport.left + margin,
            viewport.bottom - sheetHeight - margin,
            viewport.right - margin,
            viewport.bottom - margin,
        )
        val artRegion = RectF(
            viewport.left + margin,
            viewport.top + headerHeight + margin,
            viewport.right - margin,
            sheet.top - margin,
        )
        val fitted = geometry.fitInto(artRegion.toGamepadRect())
        val artRect = fitted.artRect.toRectF()
        val hitRects = fitted.controls.associate { control ->
            control.target to control.hitRect.toRectF().withMinimumSize(dp(32f), artRect)
        }
        val selectedLayer = state.selected?.let { geometry.control(it.value)?.layer }

        title(canvas, "XBOX 360 MAPPING", viewport.left + margin, viewport.top + dp(24f), 16f)
        val status = when {
            state.pendingRevision != null -> "WAITING FOR CONTROLLER"
            state.captureTarget != null -> "PRESS A PHYSICAL INPUT"
            state.fresh -> "CONFIRMED"
            else -> "REFRESH REQUIRED"
        }
        label(canvas, status, viewport.left + margin, viewport.top + dp(41f), 8f, ACCENT)
        val tabsLeft = viewport.centerX() - dp(108f)
        button(canvas, RectF(tabsLeft, viewport.top + dp(9f), tabsLeft + dp(100f), viewport.top + dp(39f)),
            "GAMEPLAY", GamepadBinderTap.Mode(GamepadBinderMode.GAMEPLAY),
            state.mode == GamepadBinderMode.GAMEPLAY)
        button(canvas, RectF(tabsLeft + dp(104f), viewport.top + dp(9f), tabsLeft + dp(216f), viewport.top + dp(39f)),
            "TAB · INVENTORY", GamepadBinderTap.Mode(GamepadBinderMode.INVENTORY),
            state.mode == GamepadBinderMode.INVENTORY)
        val closeRect = RectF(
            viewport.right - margin - dp(68f),
            viewport.top + dp(10f),
            viewport.right - margin,
            viewport.top + dp(42f),
        )
        button(canvas, closeRect, "CLOSE", GamepadBinderTap.Close)

        val baseBitmap = base ?: loadBitmap("controller_base_black.png").also { base = it }
        canvas.drawBitmap(baseBitmap, null, artRect, paint)
        val selected = state.selected
        if (selected != null) {
            fitted.controls.firstOrNull { it.target == selected.value }?.let { control ->
                val visual = control.visualRect.toRectF()
                val overlay = layers.getOrPut(control.layer) { loadBitmap(control.layer) }
                canvas.drawBitmap(overlay, null, visual, paint)
                paint.style = Paint.Style.STROKE
                paint.strokeWidth = dp(2f)
                paint.color = ACCENT
                canvas.drawRoundRect(visual.expanded(dp(3f)), dp(7f), dp(7f), paint)
                paint.style = Paint.Style.FILL
            }
        }
        for (target in 1..17) {
            hitRects[target]?.let { tapRegions += RectF(it) to GamepadBinderTap.Select(GamepadTargetId(target)) }
        }

        drawBottomSheet(canvas, sheet, state, geometry)
        return GamepadBinderLayout(
            viewport = RectF(viewport),
            artRegion = artRegion,
            artRect = artRect,
            bottomSheet = sheet,
            targetHitRects = hitRects,
            selectedLayer = selectedLayer,
        )
    }

    fun tapAt(x: Float, y: Float): GamepadBinderTap? =
        tapRegions.asReversed().firstOrNull { it.first.contains(x, y) }?.second

    private fun drawBottomSheet(
        canvas: Canvas,
        sheet: RectF,
        state: GamepadBinderState,
        geometry: GamepadGeometry,
    ) {
        paint.color = SURFACE
        canvas.drawRoundRect(sheet, dp(14f), dp(14f), paint)
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = dp(1f)
        paint.color = BORDER
        canvas.drawRoundRect(sheet, dp(14f), dp(14f), paint)
        paint.style = Paint.Style.FILL

        val left = sheet.left + dp(14f)
        val right = sheet.right - dp(14f)
        var y = sheet.top + dp(25f)
        val selected = state.selected
        title(canvas, selected?.let(::targetLabel) ?: "SELECT A CONTROL", left, y, 15f)
        y += dp(21f)

        val stickSurface = if (state.mode == GamepadBinderMode.GAMEPLAY) {
            selected?.let { stickSurfaceFor(it.value) }
        } else null
        if (stickSurface != null) {
            val rightStick = stickSurface == 17
            if (rightStick) {
                val cameraSources = state.confirmed?.entries.orEmpty().filter { it.target.value == 26 }
                val configured = cameraSources.size == 1 && cameraSources.single().source.value == 0x0301
                button(
                    canvas,
                    RectF(left, y, right, y + dp(31f)),
                    if (configured) "CAMERA · MOUSE X/Y  ✓" else "USE MOUSE X/Y FOR CAMERA",
                    if (state.fresh && state.pendingRevision == null) GamepadBinderTap.UseMouseLook else null,
                    selected?.value == 26,
                )
                y += dp(38f)
                val snapshot = state.confirmed
                if (snapshot != null) {
                    label(
                        canvas,
                        "ALC 0/1/0 · NATIVE %.1f".format(
                            snapshot.sensitivityQ8_8 / 256f,
                        ),
                        left,
                        y + dp(15f),
                        9f,
                        MUTED,
                    )
                    val controlsLeft = right - dp(168f)
                    val gap = dp(3f)
                    val width = (right - controlsLeft - gap) / 2f
                    listOf(
                        "S−" to GamepadBinderTap.AdjustSensitivity(-128),
                        "S+" to GamepadBinderTap.AdjustSensitivity(128),
                    ).forEachIndexed { index, item ->
                        val x = controlsLeft + index * (width + gap)
                        button(
                            canvas,
                            RectF(x, y, x + width, y + dp(27f)),
                            item.first,
                            if (state.fresh && state.pendingRevision == null) item.second else null,
                        )
                    }
                    y += dp(33f)
                }
            }
            val controls = geometry.stickSubcontrols(stickSurface).filterNot { rightStick && it == 26 }
            val gap = dp(4f)
            val cell = (right - left - gap * (controls.size - 1)) / controls.size
            controls.forEachIndexed { index, targetValue ->
                val rect = RectF(
                    left + index * (cell + gap),
                    y,
                    left + index * (cell + gap) + cell,
                    y + dp(31f),
                )
                val target = GamepadTargetId(targetValue)
                button(
                    canvas,
                    rect,
                    compactTargetLabel(targetValue),
                    GamepadBinderTap.Select(target),
                    selected == target,
                )
            }
            y += dp(38f)
        }

        val sources = state.sourcesForSelected()
        if (sources.isEmpty()) {
            label(canvas, if (state.mode == GamepadBinderMode.INVENTORY) "No mouse button assigned for Tab" else "No controller-confirmed input", left, y + dp(14f), 10f, MUTED)
            y += dp(24f)
        } else {
            sources.take(2).forEach { source ->
                label(canvas, sourceLabel(source), left, y + dp(16f), 10f, TEXT)
                val remove = RectF(right - dp(72f), y, right, y + dp(26f))
                button(canvas, remove, "REMOVE", GamepadBinderTap.Remove(source))
                y += dp(30f)
            }
        }

        val continuousMouseAxis = selected?.value == 26
        state.candidate?.let { candidate ->
            label(canvas, "Captured: ${sourceLabel(candidate.source)}", left, y + dp(15f), 10f, TEXT)
            y += dp(22f)
            label(canvas, if (state.mode == GamepadBinderMode.INVENTORY) "Used only while Tab inventory is open" else "Adds input; existing bindings stay", left, y + dp(12f), 9f, MUTED)
            y += dp(18f)
            val half = (right - left - dp(6f)) / 2f
            button(
                canvas,
                RectF(left, y, left + half, y + dp(31f)),
                if (state.candidateIsDuplicate()) "DUPLICATE" else "APPLY",
                if (state.candidateIsDuplicate()) null else GamepadBinderTap.ApplyCandidate,
            )
            button(
                canvas,
                RectF(left + half + dp(6f), y, right, y + dp(31f)),
                "DISCARD",
                GamepadBinderTap.DiscardCandidate,
            )
            y += dp(38f)
        } ?: run {
            if (state.captureTarget != null) {
                button(
                    canvas,
                    RectF(left, y, right, y + dp(32f)),
                    "CANCEL CAPTURE",
                    GamepadBinderTap.CancelCapture,
                )
            } else if (continuousMouseAxis) {
                label(
                    canvas,
                    "MOUSE X/Y USES THE CAMERA ASSIGNMENT ABOVE",
                    left,
                    y + dp(20f),
                    9f,
                    MUTED,
                )
            } else {
                button(
                    canvas,
                    RectF(left, y, right, y + dp(32f)),
                    if (state.mode == GamepadBinderMode.INVENTORY) "BIND MOUSE BUTTON FOR TAB" else "BIND PHYSICAL INPUT",
                    if (state.fresh && state.pendingRevision == null) GamepadBinderTap.BeginCapture else null,
                )
            }
            y += dp(39f)
        }

        val gap = dp(5f)
        y = maxOf(y, sheet.bottom - if (state.fresh) dp(42f) else dp(76f))
        val third = (right - left - gap * 2f) / 3f
        if (state.mapAllIndex != null || state.mapAllFinished) {
            button(canvas, RectF(left, y, left + third, y + dp(30f)), "BACK", GamepadBinderTap.MapAllBack)
            button(
                canvas,
                RectF(left + third + gap, y, left + third * 2f + gap, y + dp(30f)),
                "SKIP",
                GamepadBinderTap.MapAllSkip,
            )
            button(
                canvas,
                RectF(left + (third + gap) * 2f, y, right, y + dp(30f)),
                "CANCEL",
                GamepadBinderTap.CancelMapAll,
            )
        } else {
            button(canvas, RectF(left, y, left + third, y + dp(30f)), "CLEAR",
                if (state.mode == GamepadBinderMode.GAMEPLAY) GamepadBinderTap.ClearSelected else null)
            button(
                canvas,
                RectF(left + third + gap, y, left + third * 2f + gap, y + dp(30f)),
                "DEFAULTS",
                GamepadBinderTap.ResetDefaults,
            )
            button(canvas, RectF(left + (third + gap) * 2f, y, right, y + dp(30f)),
                if (state.mode == GamepadBinderMode.INVENTORY) "TAB DEFAULTS" else "MAP ALL",
                if (state.mode == GamepadBinderMode.INVENTORY) GamepadBinderTap.ResetDefaults else GamepadBinderTap.StartMapAll)
        }
        if (!state.fresh) {
            val refresh = RectF(left, sheet.bottom - dp(38f), right, sheet.bottom - dp(8f))
            button(canvas, refresh, "REFRESH FROM CONTROLLER", GamepadBinderTap.Refresh)
        }
        state.lastError?.let { error ->
            label(
                canvas,
                error.take(58),
                left,
                sheet.bottom - if (state.fresh) dp(48f) else dp(80f),
                8f,
                ERROR,
            )
        }
    }

    private fun button(
        canvas: Canvas,
        rect: RectF,
        text: String,
        tap: GamepadBinderTap?,
        selected: Boolean = false,
    ) {
        paint.color = if (selected) SELECTED else SURFACE_RAISED
        canvas.drawRoundRect(rect, dp(6f), dp(6f), paint)
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = dp(1f)
        paint.color = if (selected) ACCENT else BORDER
        canvas.drawRoundRect(rect, dp(6f), dp(6f), paint)
        paint.style = Paint.Style.FILL
        paint.textAlign = Paint.Align.CENTER
        paint.typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD)
        paint.textSize = dp(9f)
        paint.color = if (tap == null) MUTED else TEXT
        canvas.drawText(text, rect.centerX(), rect.centerY() - (paint.ascent() + paint.descent()) / 2f, paint)
        tap?.let { tapRegions += RectF(rect) to it }
    }

    private fun title(canvas: Canvas, value: String, x: Float, y: Float, size: Float) {
        paint.textAlign = Paint.Align.LEFT
        paint.typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD)
        paint.textSize = dp(size)
        paint.color = TEXT
        canvas.drawText(value, x, y, paint)
    }

    private fun label(canvas: Canvas, value: String, x: Float, y: Float, size: Float, color: Int) {
        paint.textAlign = Paint.Align.LEFT
        paint.typeface = Typeface.DEFAULT
        paint.textSize = dp(size)
        paint.color = color
        canvas.drawText(value, x, y, paint)
    }

    private fun loadBitmap(relative: String): Bitmap =
        assets.open("gamepad/xbox360/$relative").use { stream ->
            checkNotNull(BitmapFactory.decodeStream(stream)) { "Unable to decode gamepad asset $relative" }
        }

    private fun dp(value: Float): Float = value * density

    private fun stickSurfaceFor(target: Int): Int? = when (target) {
        in 18..21 -> 16
        in 22..26 -> 17
        16, 17 -> target
        else -> null
    }

    private fun compactTargetLabel(target: Int): String = when (target) {
        18, 22 -> "UP"
        19, 23 -> "DOWN"
        20, 24 -> "LEFT"
        21, 25 -> "RIGHT"
        16, 17 -> "CLICK"
        26 -> "MOUSE"
        else -> target.toString()
    }

    private fun GamepadRect.toRectF() = RectF(x, y, x + w, y + h)

    private fun RectF.toGamepadRect() = GamepadRect(left, top, width(), height())

    private fun RectF.expanded(amount: Float) = RectF(
        left - amount,
        top - amount,
        right + amount,
        bottom + amount,
    )

    private fun RectF.withMinimumSize(minimum: Float, bounds: RectF): RectF {
        val width = maxOf(width(), minimum).coerceAtMost(bounds.width())
        val height = maxOf(height(), minimum).coerceAtMost(bounds.height())
        val left = (centerX() - width / 2f).coerceIn(bounds.left, bounds.right - width)
        val top = (centerY() - height / 2f).coerceIn(bounds.top, bounds.bottom - height)
        return RectF(left, top, left + width, top + height)
    }

    companion object {
        private const val BACKGROUND = 0xFF070B13.toInt()
        private const val SURFACE = 0xFF0B121E.toInt()
        private const val SURFACE_RAISED = 0xFF101A2A.toInt()
        private const val SELECTED = 0xFF193968.toInt()
        private const val BORDER = 0xFF264164.toInt()
        private const val MUTED = 0xFF7E9ECF.toInt()
        private const val TEXT = 0xFFF4F8FF.toInt()
        private const val ACCENT = 0xFF4EA3FF.toInt()
        private const val ERROR = 0xFFFF7474.toInt()
    }
}
