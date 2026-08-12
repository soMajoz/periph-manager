package com.periphmanager.android.ui

import com.periphmanager.android.state.GamepadMappingSnapshot
import com.periphmanager.android.state.GamepadMutation
import com.periphmanager.android.state.GamepadSourceId
import com.periphmanager.android.state.GamepadTargetId
import com.periphmanager.android.transport.GamepadCaptureEvent

sealed interface GamepadBinderExternalAction {
    data object Refresh : GamepadBinderExternalAction
    data class BeginCapture(val target: GamepadTargetId) : GamepadBinderExternalAction
    data object CancelCapture : GamepadBinderExternalAction
    data class Mutate(val mutation: GamepadMutation) : GamepadBinderExternalAction
    data object Close : GamepadBinderExternalAction
}

data class GamepadBinderCandidate(
    val source: GamepadSourceId,
    val target: GamepadTargetId,
)

class GamepadBinderState {
    var open: Boolean = false
        private set
    var selected: GamepadTargetId? = null
        private set
    var confirmed: GamepadMappingSnapshot? = null
        private set
    var fresh: Boolean = false
        private set
    var captureTarget: GamepadTargetId? = null
        private set
    var candidate: GamepadBinderCandidate? = null
        private set
    var pendingRevision: Long? = null
        private set
    var lastError: String? = null
        private set
    var mapAllOrder: List<Int> = emptyList()
        private set
    var mapAllIndex: Int? = null
        private set
    var mapAllFinished: Boolean = false
        private set

    val mapAllTarget: GamepadTargetId?
        get() = mapAllIndex?.let { index -> mapAllOrder.getOrNull(index) }?.let(::GamepadTargetId)

    fun open(snapshot: GamepadMappingSnapshot?) {
        open = true
        selected = selected ?: GamepadTargetId(1)
        confirmed = snapshot
        fresh = snapshot != null
        captureTarget = null
        candidate = null
        pendingRevision = null
        lastError = null
    }

    fun close(): GamepadBinderExternalAction {
        open = false
        captureTarget = null
        candidate = null
        cancelMapAll()
        return GamepadBinderExternalAction.Close
    }

    fun select(target: GamepadTargetId) {
        selected = target
        candidate = null
        lastError = null
    }

    fun beginCapture(): GamepadBinderExternalAction {
        ensureMutable()
        val target = checkNotNull(selected) { "Select a controller control first." }
        require(target.value != 26) {
            "Mouse X/Y is a continuous camera axis; use the dedicated camera assignment."
        }
        captureTarget = target
        candidate = null
        lastError = null
        return GamepadBinderExternalAction.BeginCapture(target)
    }

    fun cancelCapture(): GamepadBinderExternalAction {
        captureTarget = null
        candidate = null
        return GamepadBinderExternalAction.CancelCapture
    }

    fun acceptCapture(event: GamepadCaptureEvent): Boolean {
        if (captureTarget != event.target) return false
        captureTarget = null
        candidate = GamepadBinderCandidate(event.source, event.target)
        lastError = null
        return true
    }

    fun candidateIsDuplicate(): Boolean {
        val current = candidate ?: return false
        val sources = confirmed?.entries.orEmpty().filter { it.target == current.target }
        return sources.size == 1 && sources.single().source == current.source
    }

    fun applyCandidate(): GamepadBinderExternalAction {
        val current = checkNotNull(candidate) { "No captured input is waiting for review." }
        check(!candidateIsDuplicate()) { "This input is already assigned to the selected control." }
        val revision = beginMutation()
        candidate = null
        return GamepadBinderExternalAction.Mutate(
            GamepadMutation.replaceTarget(revision, current.target, current.source),
        )
    }

    fun discardCandidate() {
        candidate = null
    }

    fun remove(source: GamepadSourceId): GamepadBinderExternalAction {
        val target = checkNotNull(selected) { "Select a controller control first." }
        return GamepadBinderExternalAction.Mutate(
            GamepadMutation.remove(beginMutation(), target, source),
        )
    }

    fun clearSelected(): GamepadBinderExternalAction {
        val target = checkNotNull(selected) { "Select a controller control first." }
        return GamepadBinderExternalAction.Mutate(
            GamepadMutation.clearTarget(beginMutation(), target),
        )
    }

    fun resetDefaults(): GamepadBinderExternalAction =
        GamepadBinderExternalAction.Mutate(GamepadMutation.resetDefaults(beginMutation()))

    fun useMouseLook(): GamepadBinderExternalAction? {
        val target = GamepadTargetId(26)
        val source = GamepadSourceId(0x0301)
        val sources = confirmed?.entries.orEmpty().filter { it.target == target }
        if (sources.size == 1 && sources.single().source == source) {
            return null
        }
        return GamepadBinderExternalAction.Mutate(
            GamepadMutation.replaceTarget(beginMutation(), target, source),
        )
    }

    fun adjustMouseSensitivity(deltaQ8_8: Int): GamepadBinderExternalAction? {
        val current = checkNotNull(confirmed) { "Controller mapping is not synchronized." }.sensitivityQ8_8
        val value = (current + deltaQ8_8).coerceIn(16, 4096)
        if (value == current) return null
        return GamepadBinderExternalAction.Mutate(
            GamepadMutation.setSensitivity(beginMutation(), value),
        )
    }

    fun adjustMouseDeadzone(delta: Int): GamepadBinderExternalAction? {
        val snapshot = checkNotNull(confirmed) { "Controller mapping is not synchronized." }
        val value = (snapshot.deadzone + delta).coerceIn(0, snapshot.radialMax)
        if (value == snapshot.deadzone) return null
        return GamepadBinderExternalAction.Mutate(
            GamepadMutation.setDeadzone(beginMutation(), value),
        )
    }

    fun acceptConfirmed(snapshot: GamepadMappingSnapshot): Boolean {
        val current = confirmed
        if (current != null && snapshot.revision == current.revision && snapshot != current) return false
        if (current != null && !revisionIsNewerOrEqual(snapshot.revision, current.revision)) return false
        pendingRevision?.let { expected ->
            if (snapshot.revision != expected) return false
            pendingRevision = null
            advanceMapAllAfterConfirmation()
        }
        confirmed = snapshot
        fresh = true
        lastError = null
        return true
    }

    fun rejectPending(error: String) {
        pendingRevision = null
        captureTarget = null
        lastError = error
    }

    fun markTimeout(error: String) {
        lastError = error
    }

    fun showError(error: String) {
        lastError = error
    }

    fun markEventGap(): GamepadBinderExternalAction {
        fresh = false
        pendingRevision = null
        captureTarget = null
        candidate = null
        return GamepadBinderExternalAction.Refresh
    }

    fun replaceSession() {
        confirmed = null
        fresh = false
        pendingRevision = null
        captureTarget = null
        candidate = null
        lastError = null
    }

    fun startMapAll(geometry: GamepadGeometry) {
        mapAllOrder = geometry.focusOrder.filterNot { it == 26 }
        mapAllIndex = if (mapAllOrder.isEmpty()) null else 0
        mapAllFinished = mapAllOrder.isEmpty()
        mapAllTarget?.let(::select)
    }

    fun mapAllSkip() {
        val index = mapAllIndex ?: return
        val next = index + 1
        if (next >= mapAllOrder.size) {
            mapAllIndex = null
            mapAllFinished = true
        } else {
            mapAllIndex = next
            selected = GamepadTargetId(mapAllOrder[next])
        }
        candidate = null
    }

    fun mapAllBack() {
        val index = mapAllIndex
        when {
            index != null -> {
                val previous = (index - 1).coerceAtLeast(0)
                mapAllIndex = previous
                selected = GamepadTargetId(mapAllOrder[previous])
            }
            mapAllFinished && mapAllOrder.isNotEmpty() -> {
                mapAllIndex = mapAllOrder.lastIndex
                mapAllFinished = false
                selected = GamepadTargetId(mapAllOrder.last())
            }
        }
        candidate = null
    }

    fun cancelMapAll() {
        mapAllOrder = emptyList()
        mapAllIndex = null
        mapAllFinished = false
        candidate = null
    }

    fun sourcesForSelected(): List<GamepadSourceId> {
        val target = selected ?: return emptyList()
        return confirmed?.entries.orEmpty().filter { it.target == target }.map { it.source }
    }

    private fun ensureMutable() {
        check(fresh) { "Refresh the controller mapping before changing it." }
        check(pendingRevision == null) { "A controller mapping change is already pending." }
    }

    private fun beginMutation(): Long {
        ensureMutable()
        val revision = checkNotNull(confirmed) { "Controller mapping is not synchronized." }.revision
        check(revision < 0xffff_ffffL) { "Controller mapping revision overflow." }
        pendingRevision = revision + 1
        lastError = null
        return revision
    }

    private fun advanceMapAllAfterConfirmation() {
        if (mapAllIndex != null) mapAllSkip()
    }

    private fun revisionIsNewerOrEqual(candidate: Long, current: Long): Boolean {
        val distance = (candidate - current) and 0xffff_ffffL
        return distance == 0L || distance < 0x8000_0000L
    }
}
