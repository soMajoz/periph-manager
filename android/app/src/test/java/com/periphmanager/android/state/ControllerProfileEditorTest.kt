package com.periphmanager.android.state

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNull

class ControllerProfileEditorTest {
    @Test
    fun renameAndOrderEditsRemainControllerParameterPayloads() {
        assertEquals(
            "{\"AK-47\":\"Main\"}",
            ControllerProfileEditor.rename("{}", "AK-47", "  Main  "),
        )
        assertEquals(
            "[\"LR-300\",\"AK-47\",\"SAR\"]",
            ControllerProfileEditor.move(
                "[\"AK-47\",\"LR-300\"]",
                listOf("AK-47", "LR-300", "SAR"),
                "LR-300",
                -1,
            ),
        )
    }

    @Test
    fun duplicatePhysicalActivationBindIsRejectedBeforeTheWire() {
        val params = mapOf(
            "w_AK-47_bind" to "Mouse 4",
            "w_LR-300_bind" to "Unbound",
        )
        assertEquals(
            "Mouse 4 is already assigned to AK-47",
            ControllerProfileEditor.bindingConflict(params, "w_LR-300_bind", "  Mouse 4 "),
        )
        assertNull(ControllerProfileEditor.bindingConflict(params, "w_LR-300_bind", "Unbound"))
        assertEquals("Mouse 4", ControllerProfileEditor.normalizeBind("  Mouse   4 "))
        assertEquals("Unbound", ControllerProfileEditor.normalizeBind("unbound"))
    }

    @Test
    fun activationBatchContainsProfileAndEveryModuleValue() {
        val batch = ControllerProfileEditor.activationBatch(
            mapOf(
                "w_AK-47_gas" to "1",
                "w_AK-47_sight" to "Holosight",
            ),
            "AK-47",
        )
        assertEquals("active_weapon" to "AK-47", batch.first())
        assertEquals(10, batch.size)
        assertEquals("1", batch.toMap().getValue("w_AK-47_gas"))
        assertEquals("Unbound", batch.toMap().getValue("w_AK-47_bind"))
        assertEquals("1.00", batch.toMap().getValue("w_AK-47_hipfire"))
        assertEquals("1.43", batch.toMap().getValue("w_AK-47_burst_delay"))
    }
}
