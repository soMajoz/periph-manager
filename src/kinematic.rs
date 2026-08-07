use std::f32::consts::PI;

pub const TREMOR_FREQUENCY_HZ: f32 = 10.0;
pub const MAX_TREMOR_UNITS: f32 = 2.0;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TremorMode {
    Off,
    RustBasic,
    RustAdvanced,
}

pub fn smoothstep(progress: f32) -> f32 {
    let u = progress.clamp(0.0, 1.0);
    u * u * (3.0 - 2.0 * u)
}

pub fn smoothstep_velocity(progress: f32) -> f32 {
    let u = progress.clamp(0.0, 1.0);
    6.0 * u * (1.0 - u)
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

/// Calculate one position on the deterministic kinematic trajectory.
///
/// `elapsed_ms` is used only for the 10 Hz tremor phase. `phase_seed` makes
/// consecutive shots independent without introducing a random source.
pub fn kinematic_position(
    target_x: f32,
    target_y: f32,
    progress: f32,
    strength: f32,
    enabled: bool,
    phase_seed: u32,
    elapsed_ms: f32,
) -> (f32, f32) {
    kinematic_position_with_mode(
        target_x,
        target_y,
        progress,
        strength,
        if enabled { TremorMode::RustBasic } else { TremorMode::Off },
        phase_seed,
        elapsed_ms,
    )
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
        TremorMode::RustBasic => (smoothstep(u), smoothstep_velocity(u), 0.0),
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

#[cfg(test)]
mod tests {
    use super::{kinematic_position, smoothstep, smoothstep_velocity};

    #[test]
    fn smoothstep_has_zero_velocity_at_both_endpoints() {
        assert_eq!(smoothstep(0.0), 0.0);
        assert_eq!(smoothstep(1.0), 1.0);
        assert_eq!(smoothstep_velocity(0.0), 0.0);
        assert_eq!(smoothstep_velocity(1.0), 0.0);
    }

    #[test]
    fn disabled_kinematic_motion_is_the_linear_baseline() {
        assert_eq!(kinematic_position(100.0, -50.0, 0.25, 1.0, false, 0, 25.0), (25.0, -12.5));
    }

    #[test]
    fn enabled_kinematic_motion_preserves_the_exact_endpoint() {
        assert_eq!(kinematic_position(100.0, -50.0, 0.0, 1.0, true, 0, 25.0), (0.0, 0.0));
        assert_eq!(kinematic_position(100.0, -50.0, 1.0, 1.0, true, 0, 25.0), (100.0, -50.0));
    }

    #[test]
    fn enabled_kinematic_motion_has_bounded_intermediate_deviation() {
        let target = (100.0, -50.0);
        for step in 0..=100 {
            let u = step as f32 / 100.0;
            let actual = kinematic_position(target.0, target.1, u, 2.0, true, 7, 25.0);
            let baseline = (target.0 * u, target.1 * u);
            assert!((actual.0 - baseline.0).abs() <= 12.0);
            assert!((actual.1 - baseline.1).abs() <= 12.0);
        }
    }

    #[test]
    fn independent_tremor_phases_do_not_force_a_diagonal_line() {
        let actual = kinematic_position(0.0, 0.0, 0.4, 1.0, true, 3, 25.0);
        assert!((actual.0 + actual.1).abs() > 0.001);
    }
}
