use std::f32::consts::PI;

pub const TREMOR_FREQUENCY_HZ: f32 = 10.0;
pub const MAX_TREMOR_UNITS: f32 = 2.0;
pub const RANDOM_RADIUS_BASE_UNITS: f32 = 0.75;
pub const RANDOM_RADIUS_PER_STRENGTH_UNITS: f32 = 0.75;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TremorMode {
    Off,
    RustAdvanced,
}

/// Maximum deviation of a cumulative recoil-table endpoint. The small first-
/// shot radius grows smoothly through the spray; because this is an absolute
/// endpoint bound, it cannot accumulate into an unbounded random walk.
pub fn endpoint_randomization_radius(strength: f32, shot: usize, shots: usize) -> f32 {
    let bounded_strength = strength.clamp(0.1, 2.0);
    let max_radius = RANDOM_RADIUS_BASE_UNITS
        + RANDOM_RADIUS_PER_STRENGTH_UNITS * bounded_strength;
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

/// Desktop verification mirror of the controller precomputation. Runtime
/// execution remains controller-owned; a fresh seed is chosen before each
/// real spray during its existing start delay.
pub fn precompute_endpoint_offsets(shots: usize, strength: f32, seed: u32) -> Vec<(f32, f32)> {
    let mut state = seed;
    let mut offsets = Vec::with_capacity(shots);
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
        offsets.push((unit.0 * radius, unit.1 * radius));
    }
    offsets
}

/// Quintic ease-in/out used by the Rust advanced mode.  Its first and second
/// derivatives are zero at both ends, so a shot segment joins the next one
/// without an artificial pause or a velocity discontinuity.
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

/// Deterministic Rust-only trajectory model.  Apex never calls this path;
/// its controller runtime owns a separate action state machine.
pub fn kinematic_position_with_mode(
    target_x: f32,
    target_y: f32,
    progress: f32,
    strength: f32,
    mode: TremorMode,
    phase_seed: u32,
    elapsed_ms: f32,
) -> (f32, f32) {
    let u = progress.clamp(0.0, 1.0);
    if mode == TremorMode::Off {
        return (target_x * u, target_y * u);
    }
    if u <= 0.0 {
        return (0.0, 0.0);
    }
    if u >= 1.0 {
        return (target_x, target_y);
    }

    let (envelope, velocity, acceleration) = match mode {
        TremorMode::RustAdvanced => (
            smootherstep(u),
            smootherstep_velocity(u),
            smootherstep_acceleration(u),
        ),
        TremorMode::Off => (u, 1.0, 0.0),
    };
    let velocity_gate = (velocity / 1.875).clamp(0.0, 1.0);
    let acceleration_gate = (acceleration.abs() / 5.8).clamp(0.0, 1.0);
    let tremor_gate = (PI * u).sin().powi(2)
        * (0.55 + 0.30 * velocity_gate + 0.15 * acceleration_gate);
    let amplitude = (MAX_TREMOR_UNITS * (strength.clamp(0.1, 2.0) / 2.0)).min(MAX_TREMOR_UNITS);
    let phase = elapsed_ms * (2.0 * PI * TREMOR_FREQUENCY_HZ / 1000.0)
        + phase_seed as f32 * 0.7548777;
    let offset_x = phase.sin() * amplitude * tremor_gate;
    let offset_y = (phase + 1.173).sin() * amplitude * tremor_gate;
    (target_x * envelope + offset_x, target_y * envelope + offset_y)
}

/// Sample one segment of the complete trajectory.  The endpoint velocities
/// are expressed in units per segment; carrying the previous segment's
/// velocity into the next one removes the zero-velocity reset that otherwise
/// looks like a pause between consecutive points.
pub fn kinematic_segment_position(
    start_x: f32,
    start_y: f32,
    end_x: f32,
    end_y: f32,
    start_velocity_x: f32,
    start_velocity_y: f32,
    end_velocity_x: f32,
    end_velocity_y: f32,
    progress: f32,
    strength: f32,
    mode: TremorMode,
    phase_seed: u32,
    elapsed_ms: f32,
) -> (f32, f32) {
    let u = progress.clamp(0.0, 1.0);
    if u <= 0.0 { return (start_x, start_y); }
    if u >= 1.0 { return (end_x, end_y); }
    if mode == TremorMode::Off {
        return (
            start_x + (end_x - start_x) * u,
            start_y + (end_y - start_y) * u,
        );
    }

    // Cubic Hermite interpolation preserves both position and velocity at a
    // segment boundary.  The tremor remains a bounded, zero-at-endpoint
    // offset, so it cannot introduce a timing gap or endpoint error.
    let u2 = u * u;
    let u3 = u2 * u;
    let h00 = 2.0 * u3 - 3.0 * u2 + 1.0;
    let h10 = u3 - 2.0 * u2 + u;
    let h01 = -2.0 * u3 + 3.0 * u2;
    let h11 = u3 - u2;
    let base_x = h00 * start_x + h10 * start_velocity_x + h01 * end_x + h11 * end_velocity_x;
    let base_y = h00 * start_y + h10 * start_velocity_y + h01 * end_y + h11 * end_velocity_y;
    let velocity = 6.0 * u * (1.0 - u);
    let acceleration = 6.0 * (1.0 - 2.0 * u);
    let velocity_gate = (velocity / 1.5).clamp(0.0, 1.0);
    let acceleration_gate = (acceleration.abs() / 6.0).clamp(0.0, 1.0);
    let tremor_gate = (PI * u).sin().powi(2)
        * (0.55 + 0.30 * velocity_gate + 0.15 * acceleration_gate);
    let amplitude = (MAX_TREMOR_UNITS * (strength.clamp(0.1, 2.0) / 2.0)).min(MAX_TREMOR_UNITS);
    let phase = elapsed_ms * (2.0 * PI * TREMOR_FREQUENCY_HZ / 1000.0)
        + phase_seed as f32 * 0.7548777;
    (
        base_x + phase.sin() * amplitude * tremor_gate,
        base_y + (phase + 1.173).sin() * amplitude * tremor_gate,
    )
}

#[cfg(test)]
mod tests {
    use super::{
        endpoint_randomization_radius, kinematic_position_with_mode,
        kinematic_segment_position, precompute_endpoint_offsets, smootherstep,
        smootherstep_velocity, TremorMode, MAX_TREMOR_UNITS,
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
            kinematic_position_with_mode(
                100.0,
                -50.0,
                0.25,
                1.0,
                TremorMode::Off,
                0,
                25.0,
            ),
            (25.0, -12.5)
        );
    }

    #[test]
    fn enabled_kinematic_motion_preserves_the_exact_endpoint() {
        assert_eq!(
            kinematic_position_with_mode(
                100.0,
                -50.0,
                0.0,
                1.0,
                TremorMode::RustAdvanced,
                0,
                25.0,
            ),
            (0.0, 0.0)
        );
        assert_eq!(
            kinematic_position_with_mode(
                100.0,
                -50.0,
                1.0,
                1.0,
                TremorMode::RustAdvanced,
                0,
                25.0,
            ),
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
            let envelope = smootherstep(u);
            let baseline = (target.0 * envelope, target.1 * envelope);
            assert!((actual.0 - baseline.0).abs() <= MAX_TREMOR_UNITS);
            assert!((actual.1 - baseline.1).abs() <= MAX_TREMOR_UNITS);
        }
    }

    #[test]
    fn independent_tremor_phases_do_not_force_a_diagonal_line() {
        let actual = kinematic_position_with_mode(
            0.0,
            0.0,
            0.4,
            1.0,
            TremorMode::RustAdvanced,
            3,
            25.0,
        );
        assert!((actual.0 + actual.1).abs() > 0.001);
    }

    #[test]
    fn segment_endpoints_and_velocity_are_continuous() {
        let first = kinematic_segment_position(0.0, 0.0, 20.0, 10.0, 0.0, 0.0, 20.0, 10.0, 1.0, 1.0, TremorMode::RustAdvanced, 1, 20.0);
        let second = kinematic_segment_position(20.0, 10.0, 30.0, 12.0, 20.0, 10.0, 10.0, 2.0, 0.0, 1.0, TremorMode::RustAdvanced, 2, 20.0);
        assert_eq!(first, (20.0, 10.0));
        assert_eq!(second, (20.0, 10.0));
        let before = kinematic_segment_position(0.0, 0.0, 20.0, 10.0, 0.0, 0.0, 20.0, 10.0, 0.99, 1.0, TremorMode::RustAdvanced, 1, 19.0);
        let after = kinematic_segment_position(20.0, 10.0, 30.0, 12.0, 20.0, 10.0, 10.0, 2.0, 0.01, 1.0, TremorMode::RustAdvanced, 2, 21.0);
        assert!((after.0 - before.0).abs() < 1.0);
        assert!((after.1 - before.1).abs() < 1.0);
    }

    #[test]
    fn endpoint_randomization_is_bounded_and_grows_without_random_walk() {
        let shots = 128;
        let offsets = precompute_endpoint_offsets(shots, 2.0, 0x1234_5678);
        assert_eq!(offsets.len(), shots);
        for (shot, (x, y)) in offsets.into_iter().enumerate() {
            let radius = endpoint_randomization_radius(2.0, shot, shots);
            assert!(x * x + y * y <= radius * radius + 0.000_01);
        }
        assert!(endpoint_randomization_radius(1.0, 0, shots)
            < endpoint_randomization_radius(1.0, shots - 1, shots));
        assert!(endpoint_randomization_radius(2.0, shots - 1, shots) <= 2.25);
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
    fn kinematic_segments_reduce_the_linear_boundary_velocity_jump() {
        let sample = |first_segment: bool, u: f32| {
            if first_segment {
                kinematic_segment_position(
                    0.0, 0.0, 20.0, 10.0, 0.0, 0.0, 20.0, 10.0,
                    u, 1.0, TremorMode::RustAdvanced, 1, u * 100.0,
                )
            } else {
                kinematic_segment_position(
                    20.0, 10.0, 30.0, 12.0, 20.0, 10.0, 10.0, 2.0,
                    u, 1.0, TremorMode::RustAdvanced, 2, 100.0 + u * 100.0,
                )
            }
        };
        let epsilon = 0.001;
        let before = sample(true, 1.0 - epsilon);
        let boundary = sample(true, 1.0);
        let after = sample(false, epsilon);
        let incoming = ((boundary.0 - before.0) / epsilon, (boundary.1 - before.1) / epsilon);
        let outgoing = ((after.0 - boundary.0) / epsilon, (after.1 - boundary.1) / epsilon);
        let advanced_jump = (incoming.0 - outgoing.0).hypot(incoming.1 - outgoing.1);
        let linear_jump = (20.0_f32 - 10.0).hypot(10.0_f32 - 2.0);
        assert!(advanced_jump < linear_jump * 0.1,
            "advanced={advanced_jump}, linear={linear_jump}");
    }
}
