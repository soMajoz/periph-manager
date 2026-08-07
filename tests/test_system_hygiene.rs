use std::fs;
use std::path::PathBuf;

fn workspace_file(relative: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join(relative)
}

#[test]
fn active_kinematic_paths_are_deterministic_and_entropy_free() {
    let host = fs::read_to_string(workspace_file("src/profile_engine.rs")).expect("profile engine source");
    let kinematic = fs::read_to_string(workspace_file("src/kinematic.rs")).expect("host kinematic source");
    let controller = fs::read_to_string(workspace_file("firmware/esp32s3_controller/main/profile_runtime.cpp"))
        .expect("ESP32 profile runtime source");

    assert!(!host.contains("rand::thread_rng"));
    assert!(!controller.contains("esp_random"));
    assert!(!controller.contains("random_range_ms"));
    assert!(host.contains("kinematic_position"));
    assert!(kinematic.contains("smoothstep"));
    assert!(kinematic.contains("smoothstep_velocity"));
    assert!(controller.contains("smoothstep"));
    assert!(controller.contains("smoothstep_velocity"));
    assert!(controller.contains("kinematic_max_us"));
    assert!(controller.contains("esp_timer_get_time"));
    assert!(controller.contains("deterministic_cadence_ms"));
}

#[test]
fn controller_trajectory_spans_the_full_shot_period_without_pause() {
    let controller = fs::read_to_string(workspace_file("firmware/esp32s3_controller/main/profile_runtime.cpp"))
        .expect("ESP32 profile runtime source");
    assert!(controller.contains("ceilf(profile.shot_period_ms * timing_multiplier)"));
    assert!(controller.contains("next_due_us = now_us + 1000"));
    assert!(!controller.contains("inter_shot_pause_us"));
}

#[test]
fn bridge_serial_keeps_the_no_touch_namespace_and_fnv_avalanche() {
    let source = fs::read_to_string(workspace_file("firmware/rp2040_mouse_bridge/src/serial_generator.c"))
        .expect("RP2040 serial generator source");
    assert!(source.contains("2166136261u"));
    assert!(source.contains("16777619u"));
    assert!(source.contains("0x85ebca6bu"));
    assert!(source.contains("157832%04X4B"));
}

#[test]
fn bridge_interrupt_in_uses_report_id_and_descriptor_payload_size() {
    let source = fs::read_to_string(workspace_file("firmware/rp2040_mouse_bridge/src/main.c"))
        .expect("RP2040 bridge source");
    let descriptors = fs::read_to_string(workspace_file("firmware/rp2040_mouse_bridge/src/usb_descriptors.c"))
        .expect("RP2040 HID descriptors");
    // The MI_01 descriptor declares Report ID 0x11 and 19 payload bytes. A
    // zero report ID or a 20-byte payload makes TinyUSB reject the IN report,
    // leaving the host's hidden-channel sync waiting until timeout.
    assert!(source.contains("tud_hid_n_report(ITF_NUM_VENDOR, VENDOR_REPORT_ID_LONG"));
    assert!(source.contains("&tx_frame[1], PM1_FRAME_SIZE - 1"));
    assert!(descriptors.contains("0x85, 0x11"));
    assert!(descriptors.contains("0x95, 0x13"));
}

#[test]
fn host_hid_session_starts_with_the_bridge_reset_flag() {
    let source = fs::read_to_string(workspace_file("src/port_bus.rs")).expect("host bus source");
    assert!(source.contains("const HID_RESET_FLAG: u8 = 0x80"));
    assert!(source.contains("Self::hid_reset_link(&device)?"));
    assert!(!source.contains("Bridge probe write fault"));
}

#[test]
fn legacy_firmware_and_dead_ui_paths_are_removed() {
    assert!(workspace_file("firmware/esp32s3_controller").exists());
    assert!(!workspace_file("firmware/ESP32S3_Corsair_Recoil/ESP32S3_Corsair_Recoil.ino").exists());
    assert!(!workspace_file("firmware/ESP32S3_Corsair_Recoil/hid_host.c").exists());
    assert!(!workspace_file("firmware/ESP32S3_Corsair_Recoil/usb/hid.h").exists());
    assert!(!workspace_file("tools/prepare_rust_universal_pmfw.mjs").exists());
    assert!(!workspace_file("tools/normalize_pmfw.mjs").exists());

    let desktop = fs::read_to_string(workspace_file("src/main.rs")).expect("desktop source");
    assert!(!desktop.contains("render_profile_drag_preview_legacy"));
    let android = fs::read_to_string(workspace_file(
        "android/app/src/main/java/com/periphmanager/android/ui/DashboardView.kt",
    )).expect("Android dashboard source");
    assert!(!android.contains("drawMethodPacks"));
}

#[test]
fn removed_desktop_sara_runtime_is_not_in_active_sources() {
    let source = fs::read_to_string(workspace_file("src/main.rs")).expect("desktop entry point");
    assert!(!source.contains("SaraScriptEngine"));
    assert!(!source.contains("profile.lua"));
    assert!(!source.contains("PREVIEW NOTIFICATION"));
    assert!(source.contains("PC CLEANER"));
}

#[test]
fn desktop_does_not_generate_recoil_trajectories_outside_the_controller() {
    let source = fs::read_to_string(workspace_file("src/event_dispatcher.rs")).expect("event dispatcher source");
    assert!(!source.contains("ProfileCatalog::fetch_trajectory"));
    assert!(!source.contains("dispatch_vector("));
}

#[test]
fn desktop_uses_neutral_product_language_and_has_no_overlay_notifications() {
    let source = fs::read_to_string(workspace_file("src/main.rs")).expect("desktop source");
    assert!(source.contains("BASE SETTINGS"));
    assert!(source.contains("METHOD PACKS"));
    assert!(source.contains("PERIPHVAULT"));
    assert!(!source.contains("MACRO SETTINGS"));
    assert!(!source.contains("MACRO PACK LIBRARY"));
    assert!(!source.contains("PREVIEW NOTIFICATION"));
    assert!(!source.contains("overlay_notification"));
}

#[test]
fn desktop_runtime_state_uses_event_drain_instead_of_periodic_polling() {
    let main = fs::read_to_string(workspace_file("src/main.rs")).expect("desktop source");
    let sync = fs::read_to_string(workspace_file("src/device_sync.rs")).expect("device sync source");
    let bus = fs::read_to_string(workspace_file("src/port_bus.rs")).expect("transport source");
    assert!(main.contains("drain_controller_events"));
    assert!(!main.contains("poll_runtime_status"));
    assert!(!sync.contains("last_runtime_poll"));
    assert!(!sync.contains("runtime_receiver"));
    assert!(bus.contains("if line.starts_with(\"PM1 EVENT \")"));
    assert!(bus.contains("self.accept_event_line(&line)"));
}

#[test]
fn runtime_vault_is_memory_only_and_does_not_create_a_session_directory() {
    let source = fs::read_to_string(workspace_file("src/macro_vault.rs")).expect("vault source");
    let storage = fs::read_to_string(workspace_file("src/runtime_storage.rs")).expect("runtime storage source");
    assert!(source.contains("OnceLock"));
    assert!(!source.contains("save_index"));
    assert!(!source.contains("fs::create_dir_all"));
    assert!(!storage.contains("create_dir_all"));
    assert!(!storage.contains("remove_dir_all(&root"));
}
