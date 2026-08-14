use periph_manager::kinematic::{
    kinematic_position_with_mode, smootherstep, smootherstep_acceleration, smootherstep_velocity,
    TremorMode,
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
    let start =
        kinematic_position_with_mode(120.0, -80.0, 0.0, 1.4, TremorMode::RustAdvanced, 4, 0.0);
    let end =
        kinematic_position_with_mode(120.0, -80.0, 1.0, 1.4, TremorMode::RustAdvanced, 4, 100.0);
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
fn firmware_uses_the_same_spray_wide_wind_mouse_curve_and_keeps_apex_separate() {
    let firmware =
        std::fs::read_to_string("firmware/esp32s3_controller/main/profile_runtime.cpp").unwrap();
    assert!(firmware.contains("wind_mouse_segment_position"));
    assert!(firmware.contains("generate_endpoint_offsets"));
    assert!(firmware.contains("segments share their wind-adjusted boundary velocity"));
    assert!(firmware.contains("Apex does not") && firmware.contains("enter profile_runtime"));
}

#[test]
fn firmware_benchmark_measures_math_without_scheduler_preemption() {
    let firmware =
        std::fs::read_to_string("firmware/esp32s3_controller/main/profile_runtime.cpp").unwrap();
    let benchmark = firmware
        .split("ProfileRuntimeKinematicBenchmark profile_runtime_run_kinematic_benchmark")
        .nth(1)
        .expect("kinematic benchmark implementation");
    let tick_loop = benchmark
        .split("for (uint32_t index = 0; index < count; ++index)")
        .nth(1)
        .expect("kinematic tick loop");
    let enter = tick_loop
        .find("portENTER_CRITICAL(&profile_runtime_mux)")
        .expect("benchmark enters the runtime critical section");
    let calculate = tick_loop
        .find("position = wind_mouse_segment_position")
        .expect("benchmark calculation");
    let exit = tick_loop
        .find("portEXIT_CRITICAL(&profile_runtime_mux)")
        .expect("benchmark exits the runtime critical section");
    assert!(enter < calculate && calculate < exit);
}
