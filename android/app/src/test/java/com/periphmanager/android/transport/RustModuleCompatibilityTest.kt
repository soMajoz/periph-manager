package com.periphmanager.android.transport

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class RustModuleCompatibilityTest {
    private val everyModule =
        RustModuleCompatibility.HOLOSIGHT or
            RustModuleCompatibility.SIMPLE_SIGHT or
            RustModuleCompatibility.SMALL_SCOPE or
            RustModuleCompatibility.X8_SCOPE or
            RustModuleCompatibility.X16_SCOPE or
            RustModuleCompatibility.MUZZLE_BRAKE or
            RustModuleCompatibility.MUZZLE_BOOST or
            RustModuleCompatibility.SILENCER or
            RustModuleCompatibility.BURST_MODULE or
            RustModuleCompatibility.GAS_COMPRESSION or
            RustModuleCompatibility.EXTENDED_MAGS

    @Test
    fun automatic_rifles_hide_burst_and_gas_from_stale_pmfw() {
        // 0xff9 is the old package: it lacks SIMPLE_SIGHT and contains the
        // legacy HANDMADE bit. The current game matrix must win.
        val restricted = RustModuleCompatibility.restrict("AK47", 0x0ff9)
        assertFalse(restricted and RustModuleCompatibility.BURST_MODULE != 0)
        assertFalse(restricted and RustModuleCompatibility.GAS_COMPRESSION != 0)
        assertTrue(restricted and RustModuleCompatibility.SIMPLE_SIGHT != 0)
        assertTrue(restricted and RustModuleCompatibility.EXTENDED_MAGS != 0)
    }

    @Test
    fun current_matrix_preserves_supported_and_special_weapon_slots() {
        assertEquals(
            everyModule,
            RustModuleCompatibility.restrict("T1_SMG", everyModule),
        )
        assertEquals(
            0,
            RustModuleCompatibility.restrict("MINIGUN", everyModule),
        )
        assertFalse(
            RustModuleCompatibility.restrict("PYTHON", everyModule)
                .and(RustModuleCompatibility.EXTENDED_MAGS) != 0,
        )
        assertTrue(
            RustModuleCompatibility.restrict("PROTOTYPE 17", everyModule)
                .and(RustModuleCompatibility.EXTENDED_MAGS) != 0,
        )
    }
}
