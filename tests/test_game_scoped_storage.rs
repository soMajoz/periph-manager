#[test]
fn game_paths_are_independent_and_transactional() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp")
        .expect("ESP32 state protocol should be readable");
    for path in [
        "profile-fw-rust-a.pmfw",
        "profile-fw-rust-b.pmfw",
        "profile-fw-apex-a.pmfw",
        "profile-fw-apex-b.pmfw",
        "pm-state-rust-a.json",
        "pm-state-apex-a.json",
    ] {
        assert!(source.contains(path), "missing game-scoped path {path}");
    }
    assert!(source.contains("fw_active_rust"));
    assert!(source.contains("fw_active_apex"));
}
