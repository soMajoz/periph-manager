package com.periphmanager.android.transport

/**
 * Upper bound for the module capability bits accepted by the current Rust
 * item definitions. The controller PMFW remains the source of recoil data;
 * this mask prevents an older PMFW capability header from exposing modules
 * which the installed game cannot attach to a weapon.
 */
object RustModuleCompatibility {
    const val HOLOSIGHT = 1 shl 0
    const val SIMPLE_SIGHT = 1 shl 1
    const val SMALL_SCOPE = 1 shl 2
    const val X8_SCOPE = 1 shl 3
    const val X16_SCOPE = 1 shl 4
    const val MUZZLE_BRAKE = 1 shl 6
    const val MUZZLE_BOOST = 1 shl 7
    const val SILENCER = 1 shl 8
    const val BURST_MODULE = 1 shl 9
    const val GAS_COMPRESSION = 1 shl 10
    const val EXTENDED_MAGS = 1 shl 11

    private const val OPTICS = HOLOSIGHT or SIMPLE_SIGHT or SMALL_SCOPE or X8_SCOPE or X16_SCOPE
    private const val MUZZLES = MUZZLE_BRAKE or MUZZLE_BOOST or SILENCER
    private const val ALL = OPTICS or MUZZLES or BURST_MODULE or GAS_COMPRESSION or EXTENDED_MAGS
    private const val OPTICS_AND_MUZZLES = OPTICS or MUZZLES
    private const val OPTICS_MUZZLES_AND_MAG = OPTICS_AND_MUZZLES or EXTENDED_MAGS

    /** Restrict stale controller capability bits to the game's weapon matrix. */
    fun restrict(profileId: String, capabilities: Int): Int {
        val mask = when (normalize(profileId)) {
            "AK47", "LR300", "MP5A4" -> OPTICS_MUZZLES_AND_MAG
            "THOMPSON", "CUSTOMSMG", "T1SMG", "SAR", "M39", "P250", "M92", "SKS" -> ALL
            "HMLMG", "M249" -> OPTICS_AND_MUZZLES
            "PROTOTYPE17" -> OPTICS_MUZZLES_AND_MAG
            "PYTHON" -> OPTICS
            "REVOLVER" -> MUZZLES
            "MINIGUN" -> 0
            else -> null
        }
        return mask?.let { capabilities and it } ?: capabilities
    }

    private fun normalize(profileId: String): String = profileId
        .replace("_", "")
        .replace("-", "")
        .replace(" ", "")
        .uppercase()
}
