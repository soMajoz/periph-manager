package com.periphmanager.android.ui

import com.periphmanager.android.state.GamepadMappingEntry
import com.periphmanager.android.state.GamepadMappingSnapshot
import com.periphmanager.android.state.GamepadMutationOperation
import com.periphmanager.android.state.GamepadSourceId
import com.periphmanager.android.state.GamepadTargetId
import com.periphmanager.android.transport.GamepadCaptureEvent
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFails
import kotlin.test.assertFalse
import kotlin.test.assertIs
import kotlin.test.assertNull
import kotlin.test.assertTrue

class GamepadBinderStateTest {
    @Test
    fun inventoryTabMappingAcceptsOnlyMouseButtons() {
        val state = GamepadBinderState()
        state.open(snapshot(30, 8 to 0x0101))
        state.setMode(GamepadBinderMode.INVENTORY)
        state.select(GamepadTargetId(3))
        state.beginCapture()
        assertTrue(state.acceptCapture(GamepadCaptureEvent(1, 1, 4, GamepadSourceId(0x0004), GamepadTargetId(3))))
        assertTrue(state.lastError!!.contains("mouse buttons"))
        state.beginCapture()
        assertTrue(state.acceptCapture(GamepadCaptureEvent(1, 2, 260, GamepadSourceId(0x0104), GamepadTargetId(3))))
        val mutation = assertIs<GamepadBinderExternalAction.Mutate>(state.applyCandidate()).mutation
        assertEquals(GamepadMutationOperation.SET_INVENTORY_MOUSE, mutation.operation)
        assertEquals(3, mutation.target?.value)
        assertEquals(0x0104, mutation.source?.value)
    }

    @Test
    fun `right stick mouse look is explicit and idempotent`() {
        val state = GamepadBinderState()
        state.open(snapshot(12, 26 to 0x0301))
        assertEquals(null, state.useMouseLook())
        assertEquals(1, state.selected?.value)

        val withoutMouse = snapshot(13)
        state.open(withoutMouse)
        val action = assertIs<GamepadBinderExternalAction.Mutate>(state.useMouseLook())
        assertEquals(GamepadMutationOperation.REPLACE_TARGET, action.mutation.operation)
        assertEquals(26, action.mutation.target?.value)
        assertEquals(0x0301, action.mutation.source?.value)

        state.rejectPending("test")
        state.select(GamepadTargetId(26))
        assertFails { state.beginCapture() }
    }

    @Test
    fun captureReviewMutationAndConfirmationStayControllerOwned() {
        val state = GamepadBinderState()
        state.open(snapshot(7, 1 to 0x0004))
        state.select(GamepadTargetId(2))
        assertIs<GamepadBinderExternalAction.BeginCapture>(state.beginCapture())
        assertFalse(state.acceptCapture(GamepadCaptureEvent(1, 1, 4, GamepadSourceId(0x0101), GamepadTargetId(3))))
        assertTrue(state.acceptCapture(GamepadCaptureEvent(1, 2, 4, GamepadSourceId(0x0101), GamepadTargetId(2))))
        val mutation = assertIs<GamepadBinderExternalAction.Mutate>(state.applyCandidate()).mutation
        assertEquals(7, mutation.expectedRevision)
        assertEquals(GamepadMutationOperation.ADD, mutation.operation)
        assertEquals(7, state.confirmed?.revision)
        assertEquals(8, state.pendingRevision)

        state.acceptConfirmed(snapshot(8, 1 to 0x0004, 2 to 0x0101))
        assertEquals(8, state.confirmed?.revision)
        assertNull(state.pendingRevision)
    }

    @Test
    fun duplicateRemoveClearResetRejectionAndGapPreserveConfirmedState() {
        val original = snapshot(12, 1 to 0x0004, 1 to 0x0101)
        val state = GamepadBinderState()
        state.open(original)
        state.select(GamepadTargetId(1))
        state.beginCapture()
        assertTrue(state.acceptCapture(GamepadCaptureEvent(1, 1, 1, GamepadSourceId(0x0004), GamepadTargetId(1))))
        assertTrue(state.candidateIsDuplicate())
        assertFails { state.applyCandidate() }
        state.rejectPending("test replacement rejection")

        assertIs<GamepadBinderExternalAction.Mutate>(state.remove(GamepadSourceId(0x0101)))
        state.rejectPending("stale revision")
        assertEquals(original, state.confirmed)
        assertIs<GamepadBinderExternalAction.Mutate>(state.clearSelected())
        state.rejectPending("test")
        assertIs<GamepadBinderExternalAction.Mutate>(state.resetDefaults())
        state.rejectPending("test")
        assertEquals(GamepadBinderExternalAction.Refresh, state.markEventGap())
        assertEquals(original, state.confirmed)
        assertFalse(state.fresh)
        assertFails { state.clearSelected() }
        state.acceptConfirmed(snapshot(13, 1 to 0x0004))
        assertTrue(state.fresh)
    }

    @Test
    fun mapAllUsesTheExactSharedFocusOrderAndIsDeterministic() {
        val geometry = GamepadGeometry.parse(
            java.io.File(locateAssetRoot(), "geometry.json").readText(),
        ) { true }
        val state = GamepadBinderState()
        state.open(snapshot(20))
        state.startMapAll(geometry)
        val discreteOrder = geometry.focusOrder.filterNot { it == 26 }
        assertEquals(discreteOrder, state.mapAllOrder)
        assertEquals(discreteOrder.first(), state.mapAllTarget?.value)
        state.mapAllSkip()
        assertEquals(discreteOrder[1], state.mapAllTarget?.value)
        state.mapAllBack()
        assertEquals(discreteOrder.first(), state.mapAllTarget?.value)
        repeat(discreteOrder.size) { state.mapAllSkip() }
        assertTrue(state.mapAllFinished)
        state.cancelMapAll()
        assertFalse(state.mapAllFinished)
    }

    private fun snapshot(revision: Long, vararg pairs: Pair<Int, Int>) = GamepadMappingSnapshot(
        version = 2,
        revision = revision,
        entries = pairs.map { GamepadMappingEntry(GamepadTargetId(it.first), GamepadSourceId(it.second)) },
        sensitivityQ8_8 = 256,
        deadzone = 2048,
        curveQ8_8 = 256,
        radialMax = 32767,
        flags = 0,
    )

    private fun locateAssetRoot(): java.io.File {
        var cursor = java.io.File(requireNotNull(System.getProperty("user.dir"))).absoluteFile
        repeat(7) {
            java.io.File(cursor, "assets/gamepad/xbox360").takeIf { it.isDirectory }?.let { return it }
            cursor = cursor.parentFile ?: error("repository root not found")
        }
        error("repository assets not found")
    }
}
