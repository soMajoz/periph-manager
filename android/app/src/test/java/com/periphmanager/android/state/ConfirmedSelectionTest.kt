package com.periphmanager.android.state

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNull
import kotlin.test.assertTrue

class ConfirmedSelectionTest {
    @Test
    fun intermediateAndOutOfOrderConfirmationsNeverPublishTheWrongSelection() {
        val selection = ConfirmedSelection<String>()

        assertEquals("apex", selection.request("apex"))
        assertNull(selection.request("rust"))

        val outOfOrderFinal = selection.observe("rust")
        assertFalse(outOfOrderFinal.publish)
        assertNull(outOfOrderFinal.next)

        val intermediate = selection.observe("apex")
        assertFalse(intermediate.publish)
        assertEquals("rust", intermediate.next)

        val final = selection.observe("rust")
        assertTrue(final.publish)
        assertNull(final.next)
    }

    @Test
    fun repeatedRequestForTheInflightValueIsSatisfiedByOneConfirmation() {
        val selection = ConfirmedSelection<Int>()

        assertEquals(1, selection.request(1))
        assertNull(selection.request(1))

        val confirmed = selection.observe(1)
        assertTrue(confirmed.publish)
        assertNull(confirmed.next)
        assertFalse(selection.awaitingConfirmation())
    }

    @Test
    fun failedRequestAdvancesDirectlyToTheNewestPendingValue() {
        val selection = ConfirmedSelection<String>()

        assertEquals("first", selection.request("first"))
        assertNull(selection.request("second"))
        assertNull(selection.request("final"))

        assertEquals("final", selection.failed("first"))
        assertTrue(selection.awaitingConfirmation())
        assertTrue(selection.observe("final").publish)
    }
}
