use periph_manager::kinematic::{endpoint_randomization_radius, precompute_endpoint_offsets};

#[test]
fn randomized_table_points_use_a_bounded_cumulative_walk() {
    let shots = 160;
    let offsets = precompute_endpoint_offsets(shots, 2.0, 0x3141_5926);
    let mut base = (0.0_f32, 0.0_f32);
    let mut randomized = Vec::with_capacity(shots);
    for shot in 0..shots {
        // Representative recoil deltas: cumulative magnitude is intentionally
        // much larger than the allowed humanization radius.
        base.0 += (shot as f32 * 0.19).sin() * 7.0;
        base.1 += 18.0 + (shot as f32 * 0.11).cos() * 3.0;
        randomized.push((base.0 + offsets[shot].0, base.1 + offsets[shot].1));
        let error = offsets[shot].0.hypot(offsets[shot].1);
        assert!(error <= endpoint_randomization_radius(2.0, shot, shots) + 0.0001);
    }
    let final_error = offsets[shots - 1].0.hypot(offsets[shots - 1].1);
    assert!(final_error <= 2.25 + 0.0001);
    let aligned_neighbors = offsets
        .windows(2)
        .filter(|pair| pair[0].0 * pair[1].0 + pair[0].1 * pair[1].1 > 0.0)
        .count();
    assert!(aligned_neighbors > shots / 2);
}

#[test]
fn randomization_statistically_grows_later_in_the_spray() {
    let shots = 120;
    let mut early = 0.0_f32;
    let mut late = 0.0_f32;
    for seed in 1..=256 {
        let offsets = precompute_endpoint_offsets(shots, 1.0, seed);
        early += offsets[4].0.hypot(offsets[4].1);
        late += offsets[shots - 5].0.hypot(offsets[shots - 5].1);
    }
    assert!(
        late > early * 4.0,
        "early mean={}, late mean={}",
        early / 256.0,
        late / 256.0
    );
}

#[test]
fn firmware_precomputes_before_the_existing_start_delay() {
    let firmware =
        std::fs::read_to_string("firmware/esp32s3_controller/main/profile_runtime.cpp").unwrap();
    let start = firmware
        .split("if (!sequence_started)")
        .nth(1)
        .and_then(|tail| tail.split("if (now_us < next_due_us)").next())
        .expect("sequence start block");
    let prepare = start
        .find("precompute_endpoint_offsets")
        .expect("endpoint table precomputation");
    let deadline = start
        .find("next_due_us = now_us + click_offset")
        .expect("existing start deadline");
    assert!(prepare < deadline);
    assert!(firmware.contains("randomization_prepare_last_us"));
    assert!(firmware.contains("randomization_prepare_max_us"));
}
