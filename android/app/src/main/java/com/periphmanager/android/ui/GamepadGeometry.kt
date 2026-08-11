package com.periphmanager.android.ui

import android.content.res.AssetManager
import org.json.JSONObject

enum class GamepadShape { RECT, ELLIPSE }

data class GamepadRect(val x: Float, val y: Float, val w: Float, val h: Float)

data class GamepadControl(
    val target: Int,
    val shape: GamepadShape,
    val x: Float,
    val y: Float,
    val w: Float,
    val h: Float,
    val layer: String,
)

data class FittedGamepadControl(
    val target: Int,
    val shape: GamepadShape,
    val visualRect: GamepadRect,
    val hitRect: GamepadRect,
    val layer: String,
)

data class FittedGamepadGeometry(
    val artRect: GamepadRect,
    val controls: List<FittedGamepadControl>,
)

data class GamepadGeometry(
    val version: Int,
    val artWidth: Int,
    val artHeight: Int,
    val focusOrder: List<Int>,
    val controls: List<GamepadControl>,
) {
    fun control(target: Int): GamepadControl? = controls.firstOrNull { it.target == target }

    fun hitTest(normalizedX: Float, normalizedY: Float): Int? =
        controls.firstOrNull { it.target <= 17 && it.contains(normalizedX, normalizedY) }?.target

    fun stickSubcontrols(target: Int): List<Int> = when (target) {
        16 -> listOf(18, 19, 20, 21, 16)
        17 -> listOf(22, 23, 24, 25, 17, 26)
        else -> emptyList()
    }

    fun fitInto(viewport: GamepadRect): FittedGamepadGeometry {
        require(viewport.w > 0f && viewport.h > 0f)
        val artAspect = artWidth.toFloat() / artHeight.toFloat()
        val viewportAspect = viewport.w / viewport.h
        val artWidthPx: Float
        val artHeightPx: Float
        if (viewportAspect > artAspect) {
            artHeightPx = viewport.h
            artWidthPx = artHeightPx * artAspect
        } else {
            artWidthPx = viewport.w
            artHeightPx = artWidthPx / artAspect
        }
        val artRect = GamepadRect(
            viewport.x + (viewport.w - artWidthPx) / 2f,
            viewport.y + (viewport.h - artHeightPx) / 2f,
            artWidthPx,
            artHeightPx,
        )
        return FittedGamepadGeometry(
            artRect = artRect,
            controls = controls.map { control ->
                val visualRect = GamepadRect(
                    artRect.x + control.x * artRect.w,
                    artRect.y + control.y * artRect.h,
                    control.w * artRect.w,
                    control.h * artRect.h,
                )
                FittedGamepadControl(
                    target = control.target,
                    shape = control.shape,
                    visualRect = visualRect,
                    hitRect = visualRect.withMinimumSize(32f, artRect),
                    layer = control.layer,
                )
            },
        )
    }

    companion object {
        private const val ROOT = "gamepad/xbox360"
        private val expectedTargets = (1..26).toSet()

        fun load(assets: AssetManager): GamepadGeometry {
            val json = assets.open("$ROOT/geometry.json").bufferedReader().use { it.readText() }
            return parse(json) { relative ->
                runCatching { assets.open("$ROOT/$relative").use { } }.isSuccess
            }
        }

        fun parse(json: String, assetExists: (String) -> Boolean): GamepadGeometry {
            val root = JSONObject(json)
            val focusJson = root.getJSONArray("focus_order")
            val focus = List(focusJson.length()) { focusJson.getInt(it) }
            val controlsJson = root.getJSONArray("controls")
            val controls = List(controlsJson.length()) { index ->
                val item = controlsJson.getJSONObject(index)
                GamepadControl(
                    target = item.getInt("target"),
                    shape = when (item.getString("shape")) {
                        "rect" -> GamepadShape.RECT
                        "ellipse" -> GamepadShape.ELLIPSE
                        else -> throw IllegalArgumentException("unknown control shape")
                    },
                    x = item.getDouble("x").toFloat(),
                    y = item.getDouble("y").toFloat(),
                    w = item.getDouble("w").toFloat(),
                    h = item.getDouble("h").toFloat(),
                    layer = item.getString("layer"),
                )
            }
            return GamepadGeometry(
                version = root.getInt("version"),
                artWidth = root.getInt("art_width"),
                artHeight = root.getInt("art_height"),
                focusOrder = focus,
                controls = controls,
            ).also { it.validate(assetExists) }
        }
    }

    private fun validate(assetExists: (String) -> Boolean) {
        require(version == 1 && artWidth == 1545 && artHeight == 955) {
            "unsupported Xbox geometry header"
        }
        require(controls.size == 26 && focusOrder.size == 26)
        require(assetExists("controller_base_black.png"))
        require(controls.map { it.target }.toSet() == expectedTargets)
        require(focusOrder.toSet() == expectedTargets && focusOrder.distinct().size == focusOrder.size)
        controls.forEach { control ->
            require(control.x.isFinite() && control.y.isFinite() && control.w.isFinite() && control.h.isFinite())
            require(control.x >= 0f && control.y >= 0f && control.w > 0f && control.h > 0f)
            require(control.x + control.w <= 1f && control.y + control.h <= 1f)
            require(
                control.layer.startsWith("active/") &&
                    !control.layer.contains("..") &&
                    control.layer.endsWith(".png") &&
                    assetExists(control.layer),
            )
        }
    }
}

private fun GamepadRect.withMinimumSize(minimum: Float, bounds: GamepadRect): GamepadRect {
    val width = maxOf(w, minimum).coerceAtMost(bounds.w)
    val height = maxOf(h, minimum).coerceAtMost(bounds.h)
    val left = (x + w / 2f - width / 2f).coerceIn(bounds.x, bounds.x + bounds.w - width)
    val top = (y + h / 2f - height / 2f).coerceIn(bounds.y, bounds.y + bounds.h - height)
    return GamepadRect(left, top, width, height)
}

private fun GamepadControl.contains(px: Float, py: Float): Boolean {
    if (px < x || py < y || px > x + w || py > y + h) return false
    return when (shape) {
        GamepadShape.RECT -> true
        GamepadShape.ELLIPSE -> {
            val dx = (px - (x + w / 2f)) / (w / 2f)
            val dy = (py - (y + h / 2f)) / (h / 2f)
            dx * dx + dy * dy < 1f
        }
    }
}
