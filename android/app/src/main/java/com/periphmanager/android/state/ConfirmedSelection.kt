package com.periphmanager.android.state

internal data class ConfirmedSelectionObservation<T>(
    val publish: Boolean,
    val next: T? = null,
)

/**
 * Coalesces a controller selection while keeping the last confirmed value as
 * the only publishable UI state. The caller sends the non-null value returned
 * by [request], then feeds controller metadata/runtime values to [observe].
 */
internal class ConfirmedSelection<T> {
    private val lock = Any()
    private var inFlight: T? = null
    private var pending: T? = null

    fun request(value: T): T? = synchronized(lock) {
        if (inFlight == null) {
            inFlight = value
            value
        } else {
            pending = value
            null
        }
    }

    fun observe(value: T): ConfirmedSelectionObservation<T> = synchronized(lock) {
        val expected = inFlight
        if (expected != null && expected != value) {
            return@synchronized ConfirmedSelectionObservation(publish = false)
        }
        if (expected == value) inFlight = null

        if (pending == value) pending = null
        val next = pending
        if (next != null) {
            pending = null
            inFlight = next
            ConfirmedSelectionObservation(publish = false, next = next)
        } else {
            ConfirmedSelectionObservation(publish = true)
        }
    }

    fun failed(value: T): T? = synchronized(lock) {
        if (inFlight != value) return@synchronized null
        inFlight = null
        val next = pending
        pending = null
        if (next != null) inFlight = next
        next
    }

    fun awaitingConfirmation(): Boolean = synchronized(lock) { inFlight != null }

    fun awaiting(value: T): Boolean = synchronized(lock) { inFlight == value }

    fun reset() = synchronized(lock) {
        inFlight = null
        pending = null
    }
}
