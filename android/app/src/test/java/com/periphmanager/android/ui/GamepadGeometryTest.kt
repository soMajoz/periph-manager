package com.periphmanager.android.ui

import java.io.File
import kotlin.math.abs
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

class GamepadGeometryTest {
    private val expectedTargets = (1..26).toSet()
    private val expectedFocus = listOf(
        7, 8, 5, 6, 12, 15, 14, 13, 18, 19, 20, 21, 16, 17, 9, 10, 11, 3, 4, 2, 1,
        22, 23, 24, 25, 26,
    )
    private val expectedLayers = setOf(
        "active/a.png", "active/b.png", "active/back.png", "active/dpad_down.png",
        "active/dpad_left.png", "active/dpad_right.png", "active/dpad_up.png",
        "active/guide.png", "active/lb.png", "active/ls_click.png", "active/lt.png",
        "active/rb.png", "active/rs_click.png", "active/rt.png", "active/start.png",
        "active/x.png", "active/y.png",
    )

    @Test
    fun sharedGeometryHasCanonicalTargetsFocusAndExistingLayers() {
        val root = locateAssetRoot()
        val geometry = GamepadGeometry.parse(
            File(root, "geometry.json").readText(),
            assetExists = { File(root, it).isFile },
        )

        assertEquals(1, geometry.version)
        assertEquals(1545, geometry.artWidth)
        assertEquals(955, geometry.artHeight)
        assertEquals(expectedTargets, geometry.controls.map { it.target }.toSet())
        assertEquals(26, geometry.controls.size)
        assertEquals(expectedFocus, geometry.focusOrder)
        assertEquals(expectedLayers, geometry.controls.map { it.layer }.toSet())
        assertTrue(File(root, "controller_base_black.png").isFile)
        geometry.controls.forEach { control ->
            assertTrue(control.x >= 0f && control.y >= 0f)
            assertTrue(control.w > 0f && control.h > 0f)
            assertTrue(control.x + control.w <= 1f)
            assertTrue(control.y + control.h <= 1f)
            assertTrue(File(root, control.layer).isFile, "missing ${control.layer}")
        }
    }

    @Test
    fun fitAndHitTestMatchDesktopSemantics() {
        val geometry = loadFromRepository()
        val fitted = geometry.fitInto(GamepadRect(15f, 20f, 360f, 640f))

        assertTrue(abs(fitted.artRect.w / fitted.artRect.h - 1545f / 955f) < 0.001f)
        assertEquals(26, fitted.controls.size)
        fitted.controls.forEach {
            assertTrue(it.hitRect.w >= 32f, "target ${it.target} width")
            assertTrue(it.hitRect.h >= 32f, "target ${it.target} height")
            assertTrue(it.hitRect.x >= fitted.artRect.x && it.hitRect.y >= fitted.artRect.y)
            assertTrue(it.hitRect.x + it.hitRect.w <= fitted.artRect.x + fitted.artRect.w)
            assertTrue(it.hitRect.y + it.hitRect.h <= fitted.artRect.y + fitted.artRect.h)
        }

        val a = assertNotNull(geometry.control(1))
        assertEquals(GamepadShape.ELLIPSE, a.shape)
        assertEquals(1, geometry.hitTest(a.x + a.w / 2f, a.y + a.h / 2f))
        assertEquals(null, geometry.hitTest(a.x, a.y))

        val rs = assertNotNull(geometry.control(17))
        assertEquals(17, geometry.hitTest(rs.x + rs.w / 2f, rs.y + rs.h / 2f))
        assertEquals(listOf(18, 19, 20, 21, 16), geometry.stickSubcontrols(16))
        assertEquals(listOf(22, 23, 24, 25, 17, 26), geometry.stickSubcontrols(17))
    }

    @Test
    fun rejectsDuplicateMissingOutOfBoundsAndUnknownGeometry() {
        val valid = File(locateAssetRoot(), "geometry.json").readText()
        val firstControl = Regex("\\{\\s*\"target\"\\s*:\\s*1[^}]+}").find(valid)!!.value

        assertFailsGeometry(
            valid.replaceFirst(Regex("\"controls\"\\s*:\\s*\\["), "\"controls\":[${firstControl},"),
        )
        assertFailsGeometry(valid.replace(Regex("\"target\"\\s*:\\s*26"), "\"target\":27"))
        assertFailsGeometry(valid.replaceFirst(Regex("\"x\"\\s*:\\s*0\\."), "\"x\":1."))
        assertFailsGeometry(valid.replace("active/a.png", "active/missing.png"))
    }

    private fun assertFailsGeometry(json: String) {
        var failed = false
        try {
            GamepadGeometry.parse(json, assetExists = { it != "active/missing.png" })
        } catch (_: IllegalArgumentException) {
            failed = true
        }
        assertTrue(failed)
    }

    private fun loadFromRepository(): GamepadGeometry {
        val root = locateAssetRoot()
        return GamepadGeometry.parse(File(root, "geometry.json").readText()) { File(root, it).isFile }
    }

    private fun locateAssetRoot(): File {
        val workingDirectory = System.getProperty("user.dir") ?: error("user.dir is unavailable")
        var cursor = File(workingDirectory).absoluteFile
        repeat(7) {
            val candidate = File(cursor, "assets/gamepad/xbox360")
            if (candidate.isDirectory) return candidate
            cursor = cursor.parentFile ?: error("repository root not found")
        }
        error("repository assets/gamepad/xbox360 not found from $workingDirectory")
    }
}
