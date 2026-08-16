package com.periphmanager.android.ui

import com.periphmanager.android.transport.FirmwareProfile
import com.periphmanager.android.transport.FirmwareVectorPoint
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotEquals
import kotlin.test.assertTrue

class PatternPreviewModelTest {
    private val profile = FirmwareProfile(
        id = "AK47",
        label = "AK-47",
        semiAuto = false,
        capabilities = 0x0FFF,
        patternPoints = 6,
        shots = 6,
        shotPeriodMs = 100f,
        attackMs = 8f,
        points = listOf(
            FirmwareVectorPoint(0.10f, 0.55f),
            FirmwareVectorPoint(-0.18f, 0.62f),
            FirmwareVectorPoint(0.24f, 0.70f),
            FirmwareVectorPoint(-0.12f, 0.76f),
            FirmwareVectorPoint(0.20f, 0.82f),
            FirmwareVectorPoint(-0.08f, 0.88f),
        ),
    )
    private val params = mapOf(
        "sensitivity" to "0.70",
        "ads_sensitivity" to "0.70",
        "fov" to "90",
        "crouch_enabled" to "1",
        "humanizer_strength" to "1.00",
        "w_AK47_sight" to "None",
        "w_AK47_muzzle" to "None",
    )

    @Test
    fun previewKeepsIdenticalTimingAndExactShotEndpoints() {
        val preview = PatternPreviewBuilder.build(profile, params, 7u)!!
        assertEquals(preview.vanilla.shots.size, preview.randomized.shots.size)
        assertEquals(preview.vanilla.samples.last().elapsedMs, preview.randomized.samples.last().elapsedMs)
        preview.randomized.shots.forEach { shot ->
            val sample = preview.randomized.samples.first { it.elapsedMs == shot.elapsedMs }
            assertEquals(shot.x, sample.x)
            assertEquals(shot.y, sample.y)
        }
    }

    @Test
    fun previewUsesTheSameIntegerPositionsAsHidExecution() {
        val preview = PatternPreviewBuilder.build(profile, params, 11u)!!
        preview.randomized.samples.forEach { sample ->
            assertEquals(sample.x.toInt().toFloat(), sample.x)
            assertEquals(sample.y.toInt().toFloat(), sample.y)
        }
    }

    @Test
    fun jsonRecoilAnglesUseRustMouseInputScalingOnce() {
        val canonical = profile.copy(
            shots = 1,
            patternPoints = 1,
            points = listOf(FirmwareVectorPoint(0f, -3f)),
        )
        val standing = PatternPreviewBuilder.build(
            canonical,
            params + mapOf(
                "sensitivity" to "1",
                "ads_sensitivity" to "1",
                "fov" to "100",
                "crouch_enabled" to "0",
            ),
            1u,
        )!!
        assertEquals(33f, standing.vanilla.shots.single().y)

        val crouched = PatternPreviewBuilder.build(
            canonical,
            params + mapOf(
                "sensitivity" to "1",
                "ads_sensitivity" to "1",
                "fov" to "100",
                "crouch_enabled" to "1",
            ),
            1u,
        )!!
        assertEquals(17f, crouched.vanilla.shots.single().y)
    }

    @Test
    fun liveStanceOverridesTheModifierEnableFlag() {
        val canonical = profile.copy(
            shots = 1,
            patternPoints = 1,
            points = listOf(FirmwareVectorPoint(0f, -3f)),
        )
        val preview = PatternPreviewBuilder.build(
            canonical,
            params + mapOf(
                "sensitivity" to "1",
                "ads_sensitivity" to "1",
                "fov" to "100",
                "crouch_enabled" to "1",
            ),
            1u,
            crouching = false,
        )!!
        assertEquals(33f, preview.vanilla.shots.single().y)
    }

    @Test
    fun semiAutoKeepsShotEndpointsLaterallyStableButHasReturningMicroMotion() {
        val semiAuto = profile.copy(
            id = "SKS",
            semiAuto = true,
            points = profile.points.map { point -> point.copy(x = 0f) },
        )
        val preview = PatternPreviewBuilder.build(
            semiAuto,
            params + ("humanizer_strength" to "2.00"),
            0x1234_5678u,
        )!!
        assertTrue(preview.vanilla.shots.zip(preview.randomized.shots).all { (vanilla, randomized) ->
            vanilla.x == randomized.x
        })
        assertTrue(preview.vanilla.samples.zip(preview.randomized.samples).any { (vanilla, randomized) ->
            vanilla.x != randomized.x || vanilla.y != randomized.y
        })
        assertTrue(preview.randomized.samples.minOf { it.x } <= -1f)
        assertTrue(preview.randomized.samples.maxOf { it.x } >= 1f)
    }

    @Test
    fun newSeedChangesOnlyTheRandomizedTrack() {
        val first = PatternPreviewBuilder.build(profile, params, 19u)!!
        val second = PatternPreviewBuilder.build(profile, params, 20u)!!
        assertEquals(first.vanilla, second.vanilla)
        assertNotEquals(first.randomized, second.randomized)
    }
}
