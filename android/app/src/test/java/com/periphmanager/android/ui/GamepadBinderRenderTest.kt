package com.periphmanager.android.ui

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.BitmapFactory
import android.graphics.RectF
import android.view.View
import com.periphmanager.android.state.GamepadMappingSnapshot
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.annotation.GraphicsMode
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue
import java.io.File
import java.io.FileOutputStream

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
@GraphicsMode(GraphicsMode.Mode.NATIVE)
class GamepadBinderRenderTest {
    @Test
    fun supportedPhoneViewportsStayBoundedAndDoNotResizeDashboard() {
        val context = RuntimeEnvironment.getApplication()
        val geometry = GamepadGeometry.load(context.assets)
        val renderer = GamepadBinderRenderer(context.assets, density = 1f)
        val state = GamepadBinderState().apply { open(emptySnapshot()) }

        listOf(360 to 640, 412 to 732).forEach { (width, height) ->
            val bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888)
            val viewport = RectF(0f, 0f, width.toFloat(), height.toFloat())
            val layout = renderer.render(Canvas(bitmap), viewport, state, geometry)
            assertEquals(viewport, layout.viewport)
            assertTrue(viewport.contains(layout.artRect))
            assertTrue(viewport.contains(layout.bottomSheet))
            assertEquals(26, layout.targetHitRects.size)
            layout.targetHitRects.values.forEach { rect ->
                assertTrue(viewport.contains(rect))
                assertTrue(rect.width() >= 32f)
                assertTrue(rect.height() >= 32f)
            }
            assertEquals(0, layout.leaderLineCount)
            assertFalse(layout.horizontalOverflow)
            assertEquals("active/a.png", layout.selectedLayer)
            val a = checkNotNull(layout.targetHitRects[1])
            assertEquals(
                GamepadBinderTap.Select(com.periphmanager.android.state.GamepadTargetId(1)),
                renderer.tapAt(a.centerX(), a.centerY()),
            )
            assertGolden("${width}x${height}.png", bitmap)
        }

        val dashboard = DashboardView(context)
        val widthSpec = View.MeasureSpec.makeMeasureSpec(360, View.MeasureSpec.EXACTLY)
        val heightSpec = View.MeasureSpec.makeMeasureSpec(640, View.MeasureSpec.AT_MOST)
        dashboard.measure(widthSpec, heightSpec)
        val before = dashboard.measuredHeight
        dashboard.openGamepadBinder(emptySnapshot())
        dashboard.measure(widthSpec, heightSpec)
        assertEquals(before, dashboard.measuredHeight)
    }

    private fun emptySnapshot() = GamepadMappingSnapshot(
        version = 1,
        revision = 1,
        entries = emptyList(),
        sensitivityQ8_8 = 256,
        deadzone = 2048,
        curveQ8_8 = 256,
        radialMax = 32767,
        flags = 0,
    )

    private fun assertGolden(name: String, actual: Bitmap) {
        if (System.getenv("UPDATE_GAMEPAD_GOLDENS") == "1") {
            val directory = File(locateRepositoryRoot(),
                "android/app/src/test/resources/gamepad").apply { mkdirs() }
            FileOutputStream(File(directory, name)).use { output ->
                check(actual.compress(Bitmap.CompressFormat.PNG, 100, output))
            }
            return
        }
        val expected = javaClass.getResourceAsStream("/gamepad/$name")?.use(BitmapFactory::decodeStream)
            ?: error("Missing gamepad golden $name")
        assertTrue(expected.sameAs(actual), "gamepad render changed for $name")
    }

    private fun locateRepositoryRoot(): File {
        var cursor = File(requireNotNull(System.getProperty("user.dir"))).absoluteFile
        repeat(7) {
            if (File(cursor, "assets/gamepad/xbox360").isDirectory) return cursor
            cursor = cursor.parentFile ?: error("repository root not found")
        }
        error("repository root not found")
    }
}
