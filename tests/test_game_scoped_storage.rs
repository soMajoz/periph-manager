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

#[test]
fn hot_parameters_use_filesystem_storage_instead_of_one_nvs_entry_per_value() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp")
        .expect("ESP32 state protocol should be readable");
    assert!(source.contains("hot_parameter_path"));
    assert!(source.contains("migrate_hot_parameters_to_littlefs"));
    assert!(source.contains("hot_parameter_set_string(key, value)"));
    assert!(!source.contains("scoped_nvs_set_string(key, value)"));
}

#[test]
fn hot_parameter_scans_yield_to_the_controller_scheduler() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp")
        .expect("ESP32 state protocol should be readable");
    assert!(source.contains("vTaskDelay(1)"));
}

#[test]
fn hot_parameter_bulk_reads_reuse_a_bounded_runtime_cache() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp")
        .expect("ESP32 state protocol should be readable");
    assert!(source.contains("HOT_PARAMETER_CACHE_CAPACITY = 224"));
    assert!(source.contains("HOT_PARAMETER_CACHE_VALUE_MAX = 128"));
    assert!(source.contains("hot_parameter_cache_lookup"));
    assert!(source.contains("hot_parameter_cache_store"));
}

#[test]
fn apex_hot_parameters_restore_through_neutral_wire_fields() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp")
        .expect("ESP32 state protocol should be readable");
    assert!(source.contains("APEX_PARAMETER_KEYS"));
    assert!(source.contains("send_apex_hot_param_if_present"));
    assert!(source.contains("if (active_game_is_apex()) {"));
    assert!(source.contains("protocol_print(\"c1.f%02u %s\\n\""));
    assert!(source.contains("index + 6u"));
    for legacy in [
        "apex_e_action",
        "apex_jitter",
        "apex_armor_idle",
        "apex_resolution",
    ] {
        assert!(source.contains(legacy), "missing Apex storage key {legacy}");
    }
    // The Rust serializer must remain unchanged: Apex is a branch in L, not
    // a replacement of the legacy generic/weapon parameter response.
    assert!(source.contains("send_hot_param_if_present(PARAM_KEYS[index])"));
    assert!(source.contains("send_hot_param_if_present(key)"));
}

#[test]
fn active_game_switch_acks_before_profile_reload() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp")
        .expect("ESP32 state protocol should be readable");
    let context = source
        .split("bool apply_context_value")
        .nth(1)
        .and_then(|rest| rest.split("void apply_keyboard_event").next())
        .expect("active game context handler should be present");
    assert!(context.contains("schedule_profile_reload"));
    assert!(!context.contains("load_active_profile_firmware()"));
    assert!(source.contains("state_protocol_process_pending_profile_reload"));
}
