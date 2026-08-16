pub const RANDOM_RADIUS_BASE_UNITS: f32 = 0.75;
pub const RANDOM_RADIUS_PER_STRENGTH_UNITS: f32 = 0.75;
pub const WIND_MOUSE_BASE_UNITS: f32 = 0.35;
pub const WIND_MOUSE_PER_STRENGTH_UNITS: f32 = 0.35;
pub const WIND_MOUSE_ARC_GAIN: f32 = 2.0;
pub const WIND_MOUSE_ARC_FORCE_BASE_UNITS: f32 = 0.45;
pub const WIND_MOUSE_ARC_FORCE_PER_STRENGTH_UNITS: f32 = 0.25;
const WIND_MOUSE_TURN_GAIN: f32 = 0.65;
const WIND_MOUSE_TURN_NORMALIZER: f32 = 3.5;
const SEMI_AUTO_ENDPOINT_SCALE: f32 = 0.40;
const SEMI_AUTO_ENDPOINT_X_SCALE: f32 = 0.25;
const SEMI_AUTO_WIND_SCALE: f32 = 0.90;
const SEMI_AUTO_WIND_X_SCALE: f32 = 0.80;

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct SprayRandomizationPoint {
    pub endpoint_x: f32,
    pub endpoint_y: f32,
    pub wind_x: f32,
    pub wind_y: f32,
    pub arc_x: f32,
    pub arc_y: f32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TremorMode {
    Off,
    RustAdvanced,
}

/// Maximum deviation of a cumulative recoil-table endpoint. The small first-
/// shot radius grows smoothly through the spray. Correlated offsets may build
/// over adjacent shots, but this absolute bound prevents an unbounded walk.
pub fn endpoint_randomization_radius(strength: f32, shot: usize, shots: usize) -> f32 {
    let bounded_strength = strength.clamp(0.1, 2.0);
    let max_radius = RANDOM_RADIUS_BASE_UNITS + RANDOM_RADIUS_PER_STRENGTH_UNITS * bounded_strength;
    let progress = if shots <= 1 {
        0.0
    } else {
        shot.min(shots - 1) as f32 / (shots - 1) as f32
    };
    max_radius * (0.15 + 0.85 * smootherstep(progress))
}

fn xorshift32(state: &mut u32) -> u32 {
    let mut word = if *state == 0 { 0x6d2b_79f5 } else { *state };
    word ^= word << 13;
    word ^= word >> 17;
    word ^= word << 5;
    *state = word;
    word
}

fn signed_unit(raw: u16) -> f32 {
    (raw as f32 / 32767.5) - 1.0
}

fn clamp_vector(x: f32, y: f32, limit: f32) -> (f32, f32) {
    let length = x.hypot(y);
    if length > limit && length > 0.000_001 {
        let scale = limit / length;
        (x * scale, y * scale)
    } else {
        (x, y)
    }
}

/// Desktop mirror of the controller's spray precomputation. Endpoint offsets
/// form a damped, correlated walk and WindMouse forces retain their inertia
/// from one shot to the next. Both remain bounded for accuracy.
pub fn precompute_spray_randomization(
    shots: usize,
    strength: f32,
    seed: u32,
) -> Vec<SprayRandomizationPoint> {
    precompute_spray_randomization_for_profile(shots, strength, seed, false)
}

/// Profile-aware variant used by execution and the pattern viewers. Semi-auto
/// weapons keep their randomized shot endpoints very close to the canonical
/// table, especially on X. Their visible variation comes mostly from the
/// returning WindMouse micro-arc between endpoints instead of cumulative
/// left/right drift.
pub fn precompute_spray_randomization_for_profile(
    shots: usize,
    strength: f32,
    seed: u32,
    semi_auto: bool,
) -> Vec<SprayRandomizationPoint> {
    let mut state = seed;
    let mut points = Vec::with_capacity(shots);
    let mut impulse_x = 0.0_f32;
    let mut impulse_y = 0.0_f32;
    let mut offset_x = 0.0_f32;
    let mut offset_y = 0.0_f32;
    let mut wind_x = 0.0_f32;
    let mut wind_y = 0.0_f32;
    let bounded_strength = strength.clamp(0.1, 2.0);
    let wind_limit = WIND_MOUSE_BASE_UNITS + WIND_MOUSE_PER_STRENGTH_UNITS * bounded_strength;
    for shot in 0..shots {
        let mut unit = (1.0, 0.0);
        for _ in 0..32 {
            let word = xorshift32(&mut state);
            let candidate = (signed_unit(word as u16), signed_unit((word >> 16) as u16));
            let squared = candidate.0 * candidate.0 + candidate.1 * candidate.1;
            if squared > 0.000_001 && squared <= 1.0 {
                unit = candidate;
                break;
            }
        }
        let radius = endpoint_randomization_radius(strength, shot, shots);
        impulse_x = impulse_x * 0.62 + unit.0 * radius * 0.28;
        impulse_y = impulse_y * 0.62 + unit.1 * radius * 0.28;
        offset_x = offset_x * 0.88 + impulse_x;
        offset_y = offset_y * 0.88 + impulse_y;
        (offset_x, offset_y) = clamp_vector(offset_x, offset_y, radius);

        // This is the classic WindMouse recurrence: existing wind decays by
        // sqrt(3), while a new bounded random force enters through sqrt(5).
        wind_x = wind_x / 3.0_f32.sqrt() + unit.0 * wind_limit / 5.0_f32.sqrt();
        wind_y = wind_y / 3.0_f32.sqrt() + unit.1 * wind_limit / 5.0_f32.sqrt();
        (wind_x, wind_y) = clamp_vector(wind_x, wind_y, wind_limit);

        let endpoint_scale = if semi_auto {
            SEMI_AUTO_ENDPOINT_SCALE
        } else {
            1.0
        };
        let endpoint_x_scale = if semi_auto {
            SEMI_AUTO_ENDPOINT_X_SCALE
        } else {
            1.0
        };
        let wind_scale = if semi_auto { SEMI_AUTO_WIND_SCALE } else { 1.0 };
        let wind_x_scale = if semi_auto {
            SEMI_AUTO_WIND_X_SCALE
        } else {
            1.0
        };
        let scaled_wind_x = wind_x * wind_scale * wind_x_scale;
        let scaled_wind_y = wind_y * wind_scale;
        let minimum_arc_force = WIND_MOUSE_ARC_FORCE_BASE_UNITS
            + WIND_MOUSE_ARC_FORCE_PER_STRENGTH_UNITS * bounded_strength;
        let arc_length = scaled_wind_x.hypot(scaled_wind_y);
        let (arc_x, arc_y) = if arc_length > 0.000_001 {
            let scale = (minimum_arc_force / arc_length).max(1.0);
            (scaled_wind_x * scale, scaled_wind_y * scale)
        } else {
            let unit_length = unit.0.hypot(unit.1).max(0.000_001);
            (
                unit.0 * minimum_arc_force / unit_length,
                unit.1 * minimum_arc_force / unit_length,
            )
        };
        points.push(SprayRandomizationPoint {
            // Keep the initial click anchored. Correlated accumulation starts
            // immediately afterwards and remains inside the growing radius.
            endpoint_x: if shot == 0 {
                0.0
            } else {
                offset_x * endpoint_scale * endpoint_x_scale
            },
            endpoint_y: if shot == 0 {
                0.0
            } else {
                offset_y * endpoint_scale
            },
            wind_x: scaled_wind_x,
            wind_y: scaled_wind_y,
            arc_x,
            arc_y,
        });
    }
    points
}

/// Compatibility helper used by tests and preview callers that only need the
/// randomized table endpoints.
pub fn precompute_endpoint_offsets(shots: usize, strength: f32, seed: u32) -> Vec<(f32, f32)> {
    precompute_spray_randomization(shots, strength, seed)
        .into_iter()
        .map(|point| (point.endpoint_x, point.endpoint_y))
        .collect()
}

/// Quintic ease-in/out retained for the growing randomization envelope and
/// compatibility diagnostics.
pub fn smootherstep(progress: f32) -> f32 {
    let u = progress.clamp(0.0, 1.0);
    u * u * u * (u * (u * 6.0 - 15.0) + 10.0)
}

pub fn smootherstep_velocity(progress: f32) -> f32 {
    let u = progress.clamp(0.0, 1.0);
    30.0 * u * u * (u - 1.0) * (u - 1.0)
}

pub fn smootherstep_acceleration(progress: f32) -> f32 {
    let u = progress.clamp(0.0, 1.0);
    60.0 * u * (u - 1.0) * (2.0 * u - 1.0)
}

/// Compatibility entry point for single-segment diagnostics. The phase seed
/// selects a deterministic WindMouse force; elapsed time is kept in the
/// signature for older callers but the trajectory is time-normalized.
pub fn kinematic_position_with_mode(
    target_x: f32,
    target_y: f32,
    progress: f32,
    strength: f32,
    mode: TremorMode,
    phase_seed: u32,
    _elapsed_ms: f32,
) -> (f32, f32) {
    let wind = precompute_spray_randomization(1, strength, phase_seed)
        .into_iter()
        .next()
        .unwrap_or_default();
    wind_mouse_segment_position(
        0.0,
        0.0,
        target_x,
        target_y,
        target_x,
        target_y,
        target_x + wind.wind_x,
        target_y + wind.wind_y,
        wind.arc_x,
        wind.arc_y,
        progress,
        mode,
    )
}

/// Time-normalized segment of one spray-wide WindMouse trajectory. The caller
/// carries the same wind-adjusted endpoint velocity into the next segment, so
/// shot boundaries do not reset motion. Exact positions and deadlines remain
/// fixed while the full path stays continuously differentiable.
pub fn wind_mouse_segment_position(
    start_x: f32,
    start_y: f32,
    end_x: f32,
    end_y: f32,
    start_velocity_x: f32,
    start_velocity_y: f32,
    end_velocity_x: f32,
    end_velocity_y: f32,
    arc_force_x: f32,
    arc_force_y: f32,
    progress: f32,
    mode: TremorMode,
) -> (f32, f32) {
    let u = progress.clamp(0.0, 1.0);
    if u <= 0.0 {
        return (start_x, start_y);
    }
    if u >= 1.0 {
        return (end_x, end_y);
    }
    if mode == TremorMode::Off {
        return (
            start_x + (end_x - start_x) * u,
            start_y + (end_y - start_y) * u,
        );
    }

    // Cubic Hermite interpolation is the gravity/arrival component. Wind is
    // already present in the shared endpoint velocities produced for the full
    // spray, rather than being restarted inside every segment.
    let u2 = u * u;
    let u3 = u2 * u;
    let h00 = 2.0 * u3 - 3.0 * u2 + 1.0;
    let h10 = u3 - 2.0 * u2 + u;
    let h01 = -2.0 * u3 + 3.0 * u2;
    let h11 = u3 - u2;
    let base_x = h00 * start_x + h10 * start_velocity_x + h01 * end_x + h11 * end_velocity_x;
    let base_y = h00 * start_y + h10 * start_velocity_y + h01 * end_y + h11 * end_velocity_y;

    // A zero-position/zero-velocity bump makes the precomputed WindMouse
    // force survive integer HID quantization. It returns exactly to the shot
    // endpoint and cannot introduce a centre drift or a boundary jerk.
    let returning_arc = 16.0 * u2 * (1.0 - u) * (1.0 - u);
    let turning_arc = WIND_MOUSE_TURN_NORMALIZER * returning_arc * (2.0 * u - 1.0);
    (
        base_x
            + (arc_force_x * returning_arc - arc_force_y * WIND_MOUSE_TURN_GAIN * turning_arc)
                * WIND_MOUSE_ARC_GAIN,
        base_y
            + (arc_force_y * returning_arc + arc_force_x * WIND_MOUSE_TURN_GAIN * turning_arc)
                * WIND_MOUSE_ARC_GAIN,
    )
}

#[cfg(test)]
mod tests {
    use super::{
        endpoint_randomization_radius, kinematic_position_with_mode, precompute_endpoint_offsets,
        precompute_spray_randomization, precompute_spray_randomization_for_profile, smootherstep,
        smootherstep_velocity, wind_mouse_segment_position, TremorMode, WIND_MOUSE_ARC_GAIN,
        WIND_MOUSE_BASE_UNITS, WIND_MOUSE_PER_STRENGTH_UNITS,
    };

    #[test]
    fn smootherstep_has_zero_velocity_at_both_endpoints() {
        assert_eq!(smootherstep(0.0), 0.0);
        assert_eq!(smootherstep(1.0), 1.0);
        assert_eq!(smootherstep_velocity(0.0), 0.0);
        assert_eq!(smootherstep_velocity(1.0), 0.0);
    }

    #[test]
    fn disabled_kinematic_motion_is_the_linear_baseline() {
        assert_eq!(
            kinematic_position_with_mode(100.0, -50.0, 0.25, 1.0, TremorMode::Off, 0, 25.0,),
            (25.0, -12.5)
        );
    }

    #[test]
    fn enabled_kinematic_motion_preserves_the_exact_endpoint() {
        assert_eq!(
            kinematic_position_with_mode(100.0, -50.0, 0.0, 1.0, TremorMode::RustAdvanced, 0, 25.0,),
            (0.0, 0.0)
        );
        assert_eq!(
            kinematic_position_with_mode(100.0, -50.0, 1.0, 1.0, TremorMode::RustAdvanced, 0, 25.0,),
            (100.0, -50.0)
        );
    }

    #[test]
    fn enabled_kinematic_motion_has_bounded_intermediate_deviation() {
        let target = (100.0, -50.0);
        for step in 0..=100 {
            let u = step as f32 / 100.0;
            let actual = kinematic_position_with_mode(
                target.0,
                target.1,
                u,
                2.0,
                TremorMode::RustAdvanced,
                7,
                25.0,
            );
            let baseline = (target.0 * u, target.1 * u);
            let limit = (WIND_MOUSE_BASE_UNITS + WIND_MOUSE_PER_STRENGTH_UNITS * 2.0)
                * (WIND_MOUSE_ARC_GAIN + 0.25);
            assert!((actual.0 - baseline.0).abs() <= limit);
            assert!((actual.1 - baseline.1).abs() <= limit);
        }
    }

    #[test]
    fn wind_mouse_force_is_not_locked_to_a_diagonal() {
        let point = precompute_spray_randomization(1, 1.0, 3)[0];
        assert!((point.wind_x - point.wind_y).abs() > 0.001);
    }

    #[test]
    fn segment_endpoints_and_velocity_are_continuous() {
        let first = wind_mouse_segment_position(
            0.0,
            0.0,
            20.0,
            10.0,
            0.0,
            0.0,
            20.6,
            9.8,
            0.6,
            -0.2,
            1.0,
            TremorMode::RustAdvanced,
        );
        let second = wind_mouse_segment_position(
            20.0,
            10.0,
            30.0,
            12.0,
            20.6,
            9.8,
            9.6,
            2.3,
            -0.4,
            0.3,
            0.0,
            TremorMode::RustAdvanced,
        );
        assert_eq!(first, (20.0, 10.0));
        assert_eq!(second, (20.0, 10.0));
        let before = wind_mouse_segment_position(
            0.0,
            0.0,
            20.0,
            10.0,
            0.0,
            0.0,
            20.6,
            9.8,
            0.6,
            -0.2,
            0.99,
            TremorMode::RustAdvanced,
        );
        let after = wind_mouse_segment_position(
            20.0,
            10.0,
            30.0,
            12.0,
            20.6,
            9.8,
            9.6,
            2.3,
            -0.4,
            0.3,
            0.01,
            TremorMode::RustAdvanced,
        );
        assert!((after.0 - before.0).abs() < 1.0);
        assert!((after.1 - before.1).abs() < 1.0);
    }

    #[test]
    fn cumulative_endpoint_randomization_is_correlated_but_bounded() {
        let shots = 128;
        let offsets = precompute_endpoint_offsets(shots, 2.0, 0x1234_5678);
        assert_eq!(offsets.len(), shots);
        for (shot, (x, y)) in offsets.into_iter().enumerate() {
            let radius = endpoint_randomization_radius(2.0, shot, shots);
            assert!(x * x + y * y <= radius * radius + 0.000_01);
        }
        assert!(
            endpoint_randomization_radius(1.0, 0, shots)
                < endpoint_randomization_radius(1.0, shots - 1, shots)
        );
        assert!(endpoint_randomization_radius(2.0, shots - 1, shots) <= 2.25);
        let points = precompute_endpoint_offsets(shots, 2.0, 0x1234_5678);
        let aligned_neighbors = points
            .windows(2)
            .filter(|pair| pair[0].0 * pair[1].0 + pair[0].1 * pair[1].1 > 0.0)
            .count();
        assert!(aligned_neighbors > shots / 2);
    }

    #[test]
    fn endpoint_randomization_changes_between_sprays_but_is_seed_reproducible() {
        let first = precompute_endpoint_offsets(64, 1.0, 7);
        let replay = precompute_endpoint_offsets(64, 1.0, 7);
        let next = precompute_endpoint_offsets(64, 1.0, 8);
        assert_eq!(first, replay);
        assert_ne!(first, next);
    }

    #[test]
    fn semi_auto_randomization_limits_endpoint_drift_but_survives_hid_rounding() {
        let points = precompute_spray_randomization_for_profile(64, 2.0, 0x1234_5678, true);
        assert!(points
            .iter()
            .all(|point| point.endpoint_x.abs() <= 0.225_001));
        assert!(points
            .iter()
            .all(|point| point.endpoint_y.abs() <= 0.900_001));
        assert!(points.iter().any(|point| {
            (point.arc_x * WIND_MOUSE_ARC_GAIN).abs().round() >= 1.0
                || (point.arc_y * WIND_MOUSE_ARC_GAIN).abs().round() >= 1.0
        }));
    }

    #[test]
    fn perpendicular_returning_arc_survives_hid_rounding_without_endpoint_drift() {
        let positions = (0..=150)
            .map(|tick| {
                wind_mouse_segment_position(
                    0.0,
                    0.0,
                    0.0,
                    20.0,
                    0.0,
                    0.0,
                    0.0,
                    20.0,
                    0.0,
                    0.7,
                    tick as f32 / 150.0,
                    TremorMode::RustAdvanced,
                )
            })
            .collect::<Vec<_>>();
        let minimum_x = positions
            .iter()
            .map(|point| point.0.round() as i32)
            .min()
            .unwrap();
        let maximum_x = positions
            .iter()
            .map(|point| point.0.round() as i32)
            .max()
            .unwrap();
        assert!(minimum_x <= -1 && maximum_x >= 1);
        assert_eq!(positions.first().copied(), Some((0.0, 0.0)));
        assert_eq!(positions.last().copied(), Some((0.0, 20.0)));
    }

    #[test]
    fn kinematic_segments_reduce_the_linear_boundary_velocity_jump() {
        let sample = |first_segment: bool, u: f32| {
            if first_segment {
                wind_mouse_segment_position(
                    0.0,
                    0.0,
                    20.0,
                    10.0,
                    0.0,
                    0.0,
                    20.5,
                    9.8,
                    0.5,
                    -0.2,
                    u,
                    TremorMode::RustAdvanced,
                )
            } else {
                wind_mouse_segment_position(
                    20.0,
                    10.0,
                    30.0,
                    12.0,
                    20.5,
                    9.8,
                    9.7,
                    2.4,
                    -0.3,
                    0.4,
                    u,
                    TremorMode::RustAdvanced,
                )
            }
        };
        let epsilon = 0.001;
        let before = sample(true, 1.0 - epsilon);
        let boundary = sample(true, 1.0);
        let after = sample(false, epsilon);
        let incoming = (
            (boundary.0 - before.0) / epsilon,
            (boundary.1 - before.1) / epsilon,
        );
        let outgoing = (
            (after.0 - boundary.0) / epsilon,
            (after.1 - boundary.1) / epsilon,
        );
        let advanced_jump = (incoming.0 - outgoing.0).hypot(incoming.1 - outgoing.1);
        let linear_jump = (20.0_f32 - 10.0).hypot(10.0_f32 - 2.0);
        assert!(
            advanced_jump < linear_jump * 0.1,
            "advanced={advanced_jump}, linear={linear_jump}"
        );
    }
}
