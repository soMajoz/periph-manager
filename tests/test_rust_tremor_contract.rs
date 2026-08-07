use periph_manager::kinematic::{
    kinematic_position_with_mode, smootherstep, smootherstep_acceleration,
    smootherstep_velocity, TremorMode,
};

#[test]
fn advanced_rust_curve_has_zero_velocity_and_acceleration_at_boundaries() {
    assert_eq!(smootherstep(0.0), 0.0);
    assert_eq!(smootherstep(1.0), 1.0);
    assert_eq!(smootherstep_velocity(0.0), 0.0);
    assert_eq!(smootherstep_velocity(1.0), 0.0);
    assert_eq!(smootherstep_acceleration(0.0), 0.0);
    assert_eq!(smootherstep_acceleration(1.0), 0.0);
}

#[test]
fn advanced_rust_curve_preserves_exact_shot_endpoints() {
    let start = kinematic_position_with_mode(120.0, -80.0, 0.0, 1.4, TremorMode::RustAdvanced, 4, 0.0);
    let end = kinematic_position_with_mode(120.0, -80.0, 1.0, 1.4, TremorMode::RustAdvanced, 4, 100.0);
    assert_eq!(start, (0.0, 0.0));
    assert_eq!(end, (120.0, -80.0));
}

#[test]
fn advanced_rust_curve_is_continuous_without_large_intermediate_jump() {
    let mut previous = (0.0, 0.0);
    for step in 1..=100 {
        let current = kinematic_position_with_mode(
            100.0,
            -60.0,
            step as f32 / 100.0,
            1.0,
            TremorMode::RustAdvanced,
            2,
            step as f32,
        );
        assert!((current.0 - previous.0).abs() < 5.0);
        assert!((current.1 - previous.1).abs() < 5.0);
        previous = current;
    }
}

#[test]
fn firmware_uses_the_same_rust_only_curve_and_keeps_apex_separate() {
    let firmware = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/profile_runtime.cpp",
    )
    .unwrap();
    assert!(firmware.contains("smootherstep_acceleration"));
    assert!(firmware.contains("Apex does not") && firmware.contains("enter profile_runtime"));
}
