package com.periphmanager.android.state

import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import kotlin.test.assertEquals
import kotlin.test.assertTrue

@RunWith(RobolectricTestRunner::class)
class CalibrationStoreTest {
    @Test
    fun values_are_scoped_by_profile_and_module_and_exported() {
        val store = CalibrationStore(RuntimeEnvironment.getApplication())
        store.set("AK47", "Holosight", "None", 0.82f)
        store.set("AK47", "X8 Scope", "None", 1.18f)

        assertEquals(0.82f, store.multiplier("AK47", "Holosight", "None"), 0.001f)
        assertEquals(1.18f, store.multiplier("AK47", "X8 Scope", "None"), 0.001f)
        assertEquals(1.0f, store.multiplier("LR300", "Holosight", "None"), 0.001f)
        val exported = store.exportJson()
        assertTrue(exported.contains("AK47|Holosight|None"))
        assertTrue(exported.contains("AK47|X8 Scope|None"))
    }
}
