package com.periphmanager.android.transport

sealed interface BleAction {
    data object RequestPermissions : BleAction
    data class StartScan(val pairing: Boolean) : BleAction
    data class CreateBond(val address: String) : BleAction
    data class Connect(val address: String) : BleAction
    data class RetryAfter(val delayMs: Long) : BleAction
    data object Disconnect : BleAction
    data object Ignore : BleAction
}

/**
 * Pure foreground/owner policy. Android callbacks execute the returned action;
 * this model decides which observed device is allowed to become a PM1 session.
 */
class BleConnectionState {
    var ownerAddress: String? = null
        private set

    private var foreground = false
    private var permissionGranted = false
    private var pairing = false
    private var pendingBondAddress: String? = null
    private var retryAttempt = 0
    private var retryPending = false

    fun onForeground(hasPermission: Boolean, bondedOwnerAddress: String?): BleAction {
        foreground = true
        permissionGranted = hasPermission
        pairing = false
        pendingBondAddress = null
        retryPending = false
        ownerAddress = bondedOwnerAddress
        return when {
            !hasPermission -> BleAction.RequestPermissions
            bondedOwnerAddress != null -> BleAction.StartScan(pairing = false)
            else -> BleAction.Ignore
        }
    }

    fun onBackground(): BleAction {
        val wasForeground = foreground
        foreground = false
        pairing = false
        pendingBondAddress = null
        retryPending = false
        return if (wasForeground) BleAction.Disconnect else BleAction.Ignore
    }

    fun onPermissionResult(granted: Boolean): BleAction {
        if (!foreground) return BleAction.Ignore
        permissionGranted = granted
        if (!granted) {
            retryPending = false
            return BleAction.Ignore
        }
        return when {
            pairing -> BleAction.StartScan(pairing = true)
            ownerAddress != null -> BleAction.StartScan(pairing = false)
            else -> BleAction.Ignore
        }
    }

    fun onPairRequested(hasPermission: Boolean): BleAction {
        if (!foreground) return BleAction.Ignore
        pairing = true
        pendingBondAddress = null
        permissionGranted = hasPermission
        return if (hasPermission) {
            BleAction.StartScan(pairing = true)
        } else {
            BleAction.RequestPermissions
        }
    }

    fun onScanMatch(address: String, isBonded: Boolean, serviceMatches: Boolean): BleAction {
        if (!foreground || !permissionGranted || !serviceMatches) return BleAction.Ignore
        if (pairing) {
            return if (isBonded) {
                ownerAddress = address
                pairing = false
                BleAction.Connect(address)
            } else {
                pendingBondAddress = address
                BleAction.CreateBond(address)
            }
        }
        if (!isBonded || !address.equals(ownerAddress, ignoreCase = true)) return BleAction.Ignore
        return BleAction.Connect(address)
    }

    fun onBonded(address: String): BleAction {
        if (!foreground || !permissionGranted || !pairing ||
            !address.equals(pendingBondAddress, ignoreCase = true)) {
            return BleAction.Ignore
        }
        ownerAddress = address
        pairing = false
        pendingBondAddress = null
        return BleAction.Connect(address)
    }

    fun onSessionReady() {
        retryAttempt = 0
        retryPending = false
    }

    fun onDisconnected(): BleAction {
        if (!foreground || !permissionGranted || ownerAddress == null) return BleAction.Ignore
        val delay = (INITIAL_RETRY_MS shl retryAttempt.coerceAtMost(MAX_SHIFT)).coerceAtMost(MAX_RETRY_MS)
        retryAttempt += 1
        retryPending = true
        return BleAction.RetryAfter(delay)
    }

    fun onRetryTimer(): BleAction {
        if (!foreground || !permissionGranted || ownerAddress == null || !retryPending) {
            return BleAction.Ignore
        }
        retryPending = false
        return BleAction.StartScan(pairing = false)
    }

    private companion object {
        const val INITIAL_RETRY_MS = 500L
        const val MAX_RETRY_MS = 5_000L
        const val MAX_SHIFT = 4
    }
}
