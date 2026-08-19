package com.periphmanager.android.ui

import com.periphmanager.android.transport.FirmwareProfile
import kotlin.math.ceil
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min

data class PatternPreviewSample(val x: Float, val y: Float, val elapsedMs: Float)

data class PatternPreviewTrack(
    val samples: List<PatternPreviewSample>,
    val shots: List<PatternPreviewSample>,
)

data class PatternPreviewModel(
    val profileLabel: String,
    val shotPeriodMs: Float,
    val durationMs: Float,
    val vanilla: PatternPreviewTrack,
    val randomized: PatternPreviewTrack,
)

private data class SprayPoint(
    val endpointX: Float = 0f,
    val endpointY: Float = 0f,
    val windX: Float = 0f,
    val windY: Float = 0f,
    val arcX: Float = 0f,
    val arcY: Float = 0f,
)

object PatternPreviewBuilder {
    private const val PROTOTYPE17_SHOT_PERIOD_MS = 100f
    private const val RANDOM_RADIUS_BASE = 0.75f
    private const val RANDOM_RADIUS_PER_STRENGTH = 0.75f
    private const val WIND_BASE = 0.35f
    private const val WIND_PER_STRENGTH = 0.35f
    private const val WIND_ARC_GAIN = 2f
    private const val WIND_ARC_FORCE_BASE = 0.45f
    private const val WIND_ARC_FORCE_PER_STRENGTH = 0.25f
    private const val WIND_TURN_GAIN = 0.65f
    private const val WIND_TURN_NORMALIZER = 3.5f
    private const val SEMI_AUTO_ENDPOINT_SCALE = 0.40f
    private const val SEMI_AUTO_ENDPOINT_X_SCALE = 0.25f
    private const val SEMI_AUTO_WIND_SCALE = 0.90f
    private const val SEMI_AUTO_WIND_X_SCALE = 0.80f

    fun build(
        profile: FirmwareProfile,
        params: Map<String, String>,
        seed: UInt,
        crouching: Boolean? = null,
    ): PatternPreviewModel? {
        if (profile.points.isEmpty()) return null
        val keyBase = "w_${profile.id.replace(' ', '_')}"
        val extended = params["${keyBase}_extmag"].asBool()
        val bullets = min(
            profile.points.size,
            if (extended) ceil(profile.shots * 1.5f).toInt() else profile.shots,
        )
        if (bullets <= 0) return null

        val strength = (params["humanizer_strength"]?.toFloatOrNull() ?: 1f).coerceIn(0.1f, 2f)
        val spray = sprayPoints(bullets, strength, seed, profile.semiAuto)
        val timingMultiplier =
            (if (params["${keyBase}_muzzle"].equals("Muzzle Boost", true)) 0.9f else 1f) *
            (if (params["${keyBase}_burst"].asBool()) 0.70f else 1f) *
            (if (params["${keyBase}_gas"].asBool()) 1.20f else 1f)
        val basePeriodMs = if (profile.id.equals("PROTOTYPE 17", ignoreCase = true)) {
            PROTOTYPE17_SHOT_PERIOD_MS
        } else {
            profile.shotPeriodMs
        }
        val periodMs = max(1f, kotlin.math.round(basePeriodMs * timingMultiplier))
        val burstDelayMs = if (params["${keyBase}_burst"].asBool()) {
            periodMs * (params["${keyBase}_burst_delay"]?.toFloatOrNull() ?: 1.43f)
                .coerceIn(0.5f, 10f)
        } else 0f
        val vanilla = buildTrack(profile, params, bullets, periodMs, burstDelayMs, emptyList(), crouching)
        val randomized = buildTrack(profile, params, bullets, periodMs, burstDelayMs, spray, crouching)
        return PatternPreviewModel(
            profileLabel = profile.label,
            shotPeriodMs = periodMs,
            durationMs = vanilla.samples.lastOrNull()?.elapsedMs ?: periodMs * bullets,
            vanilla = vanilla,
            randomized = randomized,
        )
    }

    private fun buildTrack(
        profile: FirmwareProfile,
        params: Map<String, String>,
        bullets: Int,
        periodMs: Float,
        burstDelayMs: Float,
        spray: List<SprayPoint>,
        crouching: Boolean?,
    ): PatternPreviewTrack {
        val keyBase = "w_${profile.id.replace(' ', '_')}"
        val sensitivity = max(0.01f, params["sensitivity"]?.toFloatOrNull() ?: 0.7f)
        val adsSensitivity = max(0.01f, params["ads_sensitivity"]?.toFloatOrNull() ?: 0.7f)
        val fov = max(1f, params["fov"]?.toFloatOrNull() ?: 90f)
        val divisor = -0.03f * sensitivity * adsSensitivity * 3.0f * fov / 100f
        val sight = params["${keyBase}_sight"] ?: "None"
        val muzzle = params["${keyBase}_muzzle"] ?: "None"
        var recoilMultiplier = if (muzzle.equals("Muzzle Brake", true)) 0.5f else 1f
        if (params["${keyBase}_burst"].asBool()) recoilMultiplier *= 0.65f
        if (params["${keyBase}_gas"].asBool()) recoilMultiplier *= 1.10f
        recoilMultiplier *= (params["${keyBase}_calib"]?.toFloatOrNull() ?: 1f).coerceIn(0.25f, 2.5f)
        // The feature toggle only enables the crouch modifier.  The actual
        // stance comes from the live runtime snapshot when available.
        val crouch = crouching ?: params["crouch_enabled"].asBool(default = true)
        val stanceMultiplier = if (crouch) 0.5f else 1f
        val coefficient = stanceMultiplier * sightMultiplier(profile.id, sight) * recoilMultiplier / divisor

        var residualX = 0f
        var residualY = 0f
        var baseX = 0f
        var baseY = 0f
        var targetX = 0f
        var targetY = 0f
        var previousDeltaX = 0f
        var previousDeltaY = 0f
        val samples = ArrayList<PatternPreviewSample>()
        val shots = ArrayList<PatternPreviewSample>(bullets)
        samples += PatternPreviewSample(0f, 0f, 0f)
        val parts = max(1, ceil(periodMs / 5f).toInt())
        var elapsedMs = 0f

        repeat(bullets) { bullet ->
            val raw = profile.points[bullet]
            val intendedDeltaX = residualX + raw.x * coefficient
            val intendedDeltaY = residualY + raw.y * coefficient
            val deltaX = roundAwayFromZero(intendedDeltaX)
            val deltaY = roundAwayFromZero(intendedDeltaY)
            residualX = intendedDeltaX - deltaX
            residualY = intendedDeltaY - deltaY
            val startX = targetX
            val startY = targetY
            baseX += deltaX
            baseY += deltaY
            val point = spray.getOrNull(bullet) ?: SprayPoint()
            targetX = roundAwayFromZero(baseX + point.endpointX)
            targetY = roundAwayFromZero(baseY + point.endpointY)
            val endVelocityX = targetX - startX + point.windX
            val endVelocityY = targetY - startY + point.windY

            for (part in 1..parts) {
                val progress = part.toFloat() / parts
                val position = if (spray.isEmpty()) {
                    Pair(
                        startX + (targetX - startX) * progress,
                        startY + (targetY - startY) * progress,
                    )
                } else {
                    windMousePosition(
                        startX, startY, targetX, targetY,
                        previousDeltaX, previousDeltaY,
                        endVelocityX, endVelocityY,
                        point.arcX, point.arcY,
                        progress,
                    )
                }
                samples += PatternPreviewSample(
                    roundAwayFromZero(position.first),
                    roundAwayFromZero(position.second),
                    elapsedMs + part * periodMs / parts,
                )
            }
            elapsedMs += periodMs
            shots += PatternPreviewSample(targetX, targetY, elapsedMs)
            if (burstDelayMs > 0f && (bullet + 1) % 3 == 0 && bullet + 1 < bullets) {
                elapsedMs += burstDelayMs
            }
            previousDeltaX = endVelocityX
            previousDeltaY = endVelocityY
        }
        return PatternPreviewTrack(samples, shots)
    }

    private fun windMousePosition(
        startX: Float,
        startY: Float,
        endX: Float,
        endY: Float,
        startVelocityX: Float,
        startVelocityY: Float,
        endVelocityX: Float,
        endVelocityY: Float,
        arcForceX: Float,
        arcForceY: Float,
        progress: Float,
    ): Pair<Float, Float> {
        val u = progress.coerceIn(0f, 1f)
        if (u <= 0f) return Pair(startX, startY)
        if (u >= 1f) return Pair(endX, endY)
        val u2 = u * u
        val u3 = u2 * u
        val h00 = 2f * u3 - 3f * u2 + 1f
        val h10 = u3 - 2f * u2 + u
        val h01 = -2f * u3 + 3f * u2
        val h11 = u3 - u2
        val returningArc = 16f * u2 * (1f - u) * (1f - u)
        val turningArc = WIND_TURN_NORMALIZER * returningArc * (2f * u - 1f)
        return Pair(
            h00 * startX + h10 * startVelocityX + h01 * endX + h11 * endVelocityX +
                (arcForceX * returningArc - arcForceY * WIND_TURN_GAIN * turningArc) * WIND_ARC_GAIN,
            h00 * startY + h10 * startVelocityY + h01 * endY + h11 * endVelocityY +
                (arcForceY * returningArc + arcForceX * WIND_TURN_GAIN * turningArc) * WIND_ARC_GAIN,
        )
    }

    private fun sprayPoints(shots: Int, strength: Float, seed: UInt, semiAuto: Boolean): List<SprayPoint> {
        val random = XorShift32(seed)
        var impulseX = 0f
        var impulseY = 0f
        var offsetX = 0f
        var offsetY = 0f
        var windX = 0f
        var windY = 0f
        val windLimit = WIND_BASE + WIND_PER_STRENGTH * strength
        return List(shots) { shot ->
            var unitX = 1f
            var unitY = 0f
            for (attempt in 0 until 32) {
                val word = random.next()
                val candidateX = signedUnit((word and 0xFFFFu).toInt())
                val candidateY = signedUnit((word shr 16).toInt())
                val squared = candidateX * candidateX + candidateY * candidateY
                if (squared > 0.000001f && squared <= 1f) {
                    unitX = candidateX
                    unitY = candidateY
                    break
                }
            }
            val radius = endpointRadius(strength, shot, shots)
            impulseX = impulseX * 0.62f + unitX * radius * 0.28f
            impulseY = impulseY * 0.62f + unitY * radius * 0.28f
            offsetX = offsetX * 0.88f + impulseX
            offsetY = offsetY * 0.88f + impulseY
            clampVector(offsetX, offsetY, radius).also {
                offsetX = it.first
                offsetY = it.second
            }
            windX = windX / kotlin.math.sqrt(3f) + unitX * windLimit / kotlin.math.sqrt(5f)
            windY = windY / kotlin.math.sqrt(3f) + unitY * windLimit / kotlin.math.sqrt(5f)
            clampVector(windX, windY, windLimit).also {
                windX = it.first
                windY = it.second
            }
            val endpointScale = if (semiAuto) SEMI_AUTO_ENDPOINT_SCALE else 1f
            val endpointXScale = if (semiAuto) SEMI_AUTO_ENDPOINT_X_SCALE else 1f
            val windScale = if (semiAuto) SEMI_AUTO_WIND_SCALE else 1f
            val windXScale = if (semiAuto) SEMI_AUTO_WIND_X_SCALE else 1f
            val scaledWindX = windX * windScale * windXScale
            val scaledWindY = windY * windScale
            val minimumArcForce = WIND_ARC_FORCE_BASE + WIND_ARC_FORCE_PER_STRENGTH * strength
            val arcLength = hypot(scaledWindX, scaledWindY)
            val arcScale = if (arcLength > 0.000001f) max(1f, minimumArcForce / arcLength) else 0f
            val unitLength = hypot(unitX, unitY).coerceAtLeast(0.000001f)
            SprayPoint(
                endpointX = if (shot == 0) 0f else offsetX * endpointScale * endpointXScale,
                endpointY = if (shot == 0) 0f else offsetY * endpointScale,
                windX = scaledWindX,
                windY = scaledWindY,
                arcX = if (arcScale > 0f) scaledWindX * arcScale else unitX * minimumArcForce / unitLength,
                arcY = if (arcScale > 0f) scaledWindY * arcScale else unitY * minimumArcForce / unitLength,
            )
        }
    }

    private fun endpointRadius(strength: Float, shot: Int, shots: Int): Float {
        val maxRadius = RANDOM_RADIUS_BASE + RANDOM_RADIUS_PER_STRENGTH * strength
        val progress = if (shots <= 1) 0f else shot.coerceAtMost(shots - 1).toFloat() / (shots - 1)
        return maxRadius * (0.15f + 0.85f * smootherstep(progress))
    }

    private fun smootherstep(value: Float): Float {
        val u = value.coerceIn(0f, 1f)
        return u * u * u * (u * (u * 6f - 15f) + 10f)
    }

    private fun clampVector(x: Float, y: Float, limit: Float): Pair<Float, Float> {
        val length = hypot(x, y)
        if (length <= limit || length <= 0.000001f) return Pair(x, y)
        val scale = limit / length
        return Pair(x * scale, y * scale)
    }

    private fun sightMultiplier(profileId: String, sight: String): Float = when (sight.lowercase()) {
        "holosight" -> 1.2f
        "handmade sight", "simple sight", "simple handmade sight", "handmade" -> 0.8f
        "small scope", "8x zoom scope", "variable zoom scope" ->
            (if (usesShortScope(profileId)) 6.9f else 7.35f) * 1.5f
        "x8 scope" -> (if (usesShortScope(profileId)) 6.9f else 7.35f) * 1.5f
        "x16 scope" -> if (usesShortScope(profileId)) 13.5f else 14.7f
        else -> 1f
    }

    private fun usesShortScope(profileId: String): Boolean =
        profileId.equals("LR300", true) || profileId.equals("MP5A4", true) || profileId.equals("M249", true)

    private fun roundAwayFromZero(value: Float): Float {
        val rounded = if (value >= 0f) kotlin.math.floor(value + 0.5f) else kotlin.math.ceil(value - 0.5f)
        return if (rounded == 0f) 0f else rounded
    }

    private fun signedUnit(raw: Int): Float = raw / 32767.5f - 1f

    private fun String?.asBool(default: Boolean = false): Boolean = when {
        this == null -> default
        this == "1" || equals("true", true) -> true
        this == "0" || equals("false", true) -> false
        else -> default
    }

    private class XorShift32(seed: UInt) {
        private var state: UInt = if (seed == 0u) 0x6D2B79F5u else seed

        fun next(): UInt {
            var word = state
            word = word xor (word shl 13)
            word = word xor (word shr 17)
            word = word xor (word shl 5)
            state = word
            return word
        }
    }
}
