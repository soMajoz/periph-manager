use std::fs;
use std::path::PathBuf;

fn workspace_file(relative: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join(relative)
}

#[test]
fn active_kinematic_path_precomputes_bounded_spray_entropy_off_hot_ticks() {
    let host =
        fs::read_to_string(workspace_file("src/profile_engine.rs")).expect("profile engine source");
    let kinematic =
        fs::read_to_string(workspace_file("src/kinematic.rs")).expect("host kinematic source");
    let controller = fs::read_to_string(workspace_file(
        "firmware/esp32s3_controller/main/profile_runtime.cpp",
    ))
    .expect("ESP32 profile runtime source");

    assert!(!host.contains("rand::thread_rng"));
    assert!(!controller.contains("esp_random"));
    assert!(!controller.contains("random_range_ms"));
    assert!(host.contains("wind_mouse_segment_position"));
    assert!(kinematic.contains("precompute_endpoint_offsets"));
    assert!(!kinematic.contains("RustBasic"));
    assert!(kinematic.contains("smootherstep"));
    assert!(kinematic.contains("smootherstep_velocity"));
    assert!(kinematic.contains("smootherstep_acceleration"));
    assert!(controller.contains("smootherstep"));
    assert!(controller.contains("generate_endpoint_offsets"));
    assert!(controller.contains("randomized_endpoint_offsets[MAX_SHOTS]"));
    assert!(controller.contains("RANDOM_RADIUS_BASE_UNITS"));
    assert!(controller.contains("kinematic_max_us"));
    assert!(controller.contains("esp_timer_get_time"));
    assert!(controller.contains("random_click_range_ms"));
    assert!(controller.contains("synthetic_click_rng_state"));
    assert!(controller.contains("WIND_MOUSE_ARC_GAIN"));
}

#[test]
fn controller_trajectory_spans_the_full_shot_period_without_pause() {
    let controller = fs::read_to_string(workspace_file(
        "firmware/esp32s3_controller/main/profile_runtime.cpp",
    ))
    .expect("ESP32 profile runtime source");
    assert!(controller.contains("ceilf(segment_period_ms)"));
    assert!(controller.contains("next_due_us = now_us + 1000"));
    assert!(!controller.contains("inter_shot_pause_us"));
}

#[test]
fn semi_auto_clicker_uses_profile_cadence_and_gas_delay() {
    let controller = fs::read_to_string(workspace_file(
        "firmware/esp32s3_controller/main/profile_runtime.cpp",
    ))
    .expect("ESP32 profile runtime source");
    assert!(controller.contains("clicker_should_run(profile)"));
    assert!(controller.contains("profile.semi_auto && profile.options.auto_clicker"));
    assert!(controller.contains("profile.shot_period_ms * fire_rate_multiplier(profile)"));
    assert!(controller.contains("SEMI_AUTO_CLICK_TO_RECOIL_US"));
    assert!(controller.contains("randomized_click_period_us"));
    assert!(controller.contains("synthetic_click_period_us"));
    assert!(controller.contains("random_click_range_ms(102, 112)"));
    assert!(controller.contains("random_click_range_ms(55, 90)"));
    assert!(controller.contains("if (profile.options.gas) multiplier *= 1.20f"));
    assert!(!controller.contains("inter_shot_pause_us"));
}

#[test]
fn bridge_serial_keeps_the_no_touch_namespace_and_fnv_avalanche() {
    let source = fs::read_to_string(workspace_file(
        "firmware/rp2040_mouse_bridge/src/serial_generator.c",
    ))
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
    let descriptors = fs::read_to_string(workspace_file(
        "firmware/rp2040_mouse_bridge/src/usb_descriptors.c",
    ))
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
    ))
    .expect("Android dashboard source");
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
    let source = fs::read_to_string(workspace_file("src/event_dispatcher.rs"))
        .expect("event dispatcher source");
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
fn desktop_keyboard_actions_are_controller_owned_without_os_hooks() {
    let source = fs::read_to_string(workspace_file("src/event_dispatcher.rs"))
        .expect("event dispatcher source");
    for forbidden in [
        "RAWINPUT",
        "RegisterRawInputDevices",
        "SetWindowsHookExW",
        "WH_KEYBOARD_LL",
        "WH_MOUSE_LL",
        "GetAsyncKeyState",
        "process_raw_keyboard_input",
    ] {
        assert!(
            !source.contains(forbidden),
            "desktop must not contain {forbidden}"
        );
    }
    assert!(source.contains("begin_bind_capture(token)"));
    assert!(source.contains("accept_bind_capture"));
}

#[test]
fn desktop_binding_capture_has_no_local_egui_keyboard_fallback() {
    let source = fs::read_to_string(workspace_file("src/main.rs")).expect("dashboard source");
    assert!(!source.contains("capture_egui_keyboard_bind"));
    assert!(!source.contains("GetAsyncKeyState"));
    assert!(source.contains("ControllerEvent::BindCapture"));
}

#[test]
fn bridge_prioritizes_command_fragments_over_event_stream() {
    let source = fs::read_to_string(workspace_file("firmware/esp32s3_controller/main/main.cpp"))
        .expect("ESP32 bridge source");
    assert!(source.contains("active_stream == ResponseStream::Event"));
    assert!(
        source.contains("uxQueueMessagesWaiting(rp_responses)"),
        "a queued command response must preempt the unsolicited event stream"
    );
}

#[test]
fn hidden_reset_cancels_inflight_controller_responses_before_new_commands() {
    let protocol = fs::read_to_string(workspace_file(
        "firmware/esp32s3_controller/main/state_protocol.cpp",
    ))
    .expect("ESP32 state protocol source");
    let header = fs::read_to_string(workspace_file(
        "firmware/esp32s3_controller/main/state_protocol.hpp",
    ))
    .expect("ESP32 state protocol header");
    let main = fs::read_to_string(workspace_file("firmware/esp32s3_controller/main/main.cpp"))
        .expect("ESP32 main source");
    assert!(header.contains("state_protocol_cancel_route"));
    assert!(protocol.contains("command_route_cancelled"));
    assert!(protocol.contains("send_hot_params"));
    assert!(protocol.contains("send_active_archive"));
    assert!(protocol.contains("send_active_profile_firmware"));
    assert!(main.contains("state_protocol_cancel_route(StateProtocolRoute::Rp2040)"));
    assert!(main.contains("drop_queued_rp_commands"));
}

#[test]
fn weapon_module_edits_only_enqueue_the_selected_profile() {
    let main = fs::read_to_string(workspace_file("src/main.rs")).expect("desktop source");
    assert!(main.contains("hot_parameter_for_weapon_field"));
    assert!(main.contains("changed_fields"));
    let render_start = main
        .find("fn render_weapon_modules_content")
        .expect("weapon module renderer");
    let render_end = main[render_start..]
        .find("fn render_macro_settings")
        .map(|offset| render_start + offset)
        .expect("next renderer");
    let render = &main[render_start..render_end];
    assert!(render.contains("for field in changed_fields"));
    assert!(render.contains("queue_hot_parameter_for_key"));
    assert!(!render.contains("persist_hot_control_state();"));
}

#[test]
fn weapon_module_combos_forward_inner_selection_changes() {
    let main = fs::read_to_string(workspace_file("src/main.rs")).expect("desktop source");
    let render_start = main
        .find("fn render_weapon_modules_content")
        .expect("weapon module renderer");
    let render_end = main[render_start..]
        .find("fn render_macro_settings")
        .map(|offset| render_start + offset)
        .expect("next renderer");
    let render = &main[render_start..render_end];

    assert!(render.matches("let mut selection_changed = false;").count() >= 2);
    assert!(render.contains("selection_changed |= ui"));
    assert!(render.contains(".selectable_value"));
    assert!(
        render
            .matches("let field_changed = selection_changed;")
            .count()
            >= 2
    );
}

#[test]
fn game_navigation_uses_body_navigation_and_arrow_menu_with_progress_modal() {
    let main = fs::read_to_string(workspace_file("src/main.rs")).expect("desktop source");
    assert!(main.contains("menu_button"));
    assert!(main.contains("game_navigation_arrow"));
    assert!(main.contains("render_context_change_modal"));
    assert!(main.contains("context_selection.in_flight_target()"));
    assert!(!main.contains("game_navigation_dropdown"));
}

#[test]
fn superseded_generic_gamepad_paths_and_local_binding_authority_are_absent() {
    let active_sources = [
        "firmware/rp2040_mouse_bridge/src/main.c",
        "firmware/rp2040_mouse_bridge/src/usb_descriptors.c",
        "firmware/rp2040_mouse_bridge/src/usb_descriptors.h",
        "firmware/rp2040_mouse_bridge/src/aux_interfaces.c",
        "firmware/rp2040_mouse_bridge/src/aux_interfaces.h",
        "firmware/esp32s3_controller/main/main.cpp",
        "src/main.rs",
        "src/gamepad_binder.rs",
        "android/app/src/main/java/com/periphmanager/android/ui/GamepadBinderState.kt",
        "android/app/src/main/java/com/periphmanager/android/ui/GamepadBinderRenderer.kt",
    ];
    let forbidden = [
        "TUD_HID_REPORT_DESC_GAMEPAD",
        "CFG_TUD_HID_EP_BUFSIZE_GAMEPAD",
        "bridge_queue_gamepad_report",
        "joystick_axis_from_delta",
        "ITF_NUM_GAMEPAD",
        "PadForge",
        "GetAsyncKeyState",
        "SetWindowsHookEx",
        "RegisterRawInputDevices",
    ];
    for relative in active_sources {
        let path = workspace_file(relative);
        if !path.exists() {
            continue;
        }
        let source = fs::read_to_string(&path).expect("active implementation source");
        for term in forbidden {
            assert!(!source.contains(term), "{relative} still contains {term}");
        }
    }

    let android_state = fs::read_to_string(workspace_file(
        "android/app/src/main/java/com/periphmanager/android/state/GamepadMapping.kt",
    ))
    .expect("Android mapping model");
    assert!(!android_state.contains("SharedPreferences"));
    assert!(!android_state.contains("KeyEvent"));
    assert!(!android_state.contains("Accessibility"));
}

#[test]
fn main_gui_keeps_telegram_and_excludes_system_auditor() {
    let main = fs::read_to_string(workspace_file("src/main.rs")).expect("desktop source");
    assert!(main.contains("mod bot_service;"));
    assert!(main.contains("mod cli_console;"));
    assert!(!main.contains("mod sys_auditor;"));
    assert!(!main.contains("#[path = \"sys_auditor.rs\"]"));
}

#[test]
fn auditor_module_is_owned_only_by_dedicated_binaries() {
    let pc = fs::read_to_string(workspace_file("src/bin/pc_auditor.rs")).unwrap();
    let viewer = fs::read_to_string(workspace_file("src/bin/audit_viewer.rs")).unwrap();
    assert!(pc.contains("mod sys_auditor;"));
    assert!(viewer.contains("mod sys_auditor;"));
}

#[test]
fn desktop_dashboard_uses_product_neutral_internal_name() {
    let main = fs::read_to_string(workspace_file("src/main.rs")).expect("desktop source");
    assert!(main.contains("struct PeriphDashboard"));
    assert!(!main.contains("TelebotDashboard"));
}

#[test]
fn weapon_module_hot_updates_are_published_to_the_execution_task() {
    let runtime = fs::read_to_string(workspace_file(
        "firmware/esp32s3_controller/main/profile_runtime.cpp",
    ))
    .expect("profile runtime source");
    assert!(runtime.contains("profile_runtime_mux"));
    assert!(runtime.contains("copy_active_profile"));
    assert!(runtime.contains("profile_runtime_apply_parameter"));
}

#[test]
fn apex_connection_sync_does_not_restore_rust_pmfw_or_hot_namespace() {
    let source =
        fs::read_to_string(workspace_file("src/device_sync.rs")).expect("device sync source");
    assert!(source.contains("let controller_game = interface"));
    assert!(source.contains("let apex_context = controller_game == GameId::Apex;"));
    assert!(source.contains("DeviceSyncResult::ContextReady"));
    assert!(source.contains("Reading saved Apex controller settings"));
    assert!(source.contains("a missing Rust archive must"));
    assert!(source.contains("never make an Apex connection fail"));
    assert!(source.contains("if apex_context {"));
    assert!(source.contains("if firmware.is_some()"));
}

#[test]
fn controller_serializes_event_lines_around_command_responses() {
    let protocol = fs::read_to_string(workspace_file(
        "firmware/esp32s3_controller/main/state_protocol.cpp",
    ))
    .expect("ESP32 state protocol source");
    assert!(protocol.contains("route_stream_active"));
    assert!(protocol.contains("any_command_stream_active"));
    assert!(protocol.contains("if (any_command_stream_active()) return;"));
    assert!(protocol.contains("route_stream_active[route_index(route)].load"));
}

#[test]
fn direct_pm1_uart_is_not_contaminated_by_esp_log_frames() {
    let main = fs::read_to_string(workspace_file("firmware/esp32s3_controller/main/main.cpp"))
        .expect("ESP32 main source");
    let defaults = fs::read_to_string(workspace_file(
        "firmware/esp32s3_controller/sdkconfig.defaults",
    ))
    .expect("ESP32 sdkconfig defaults");
    let generated = fs::read_to_string(workspace_file("firmware/esp32s3_controller/sdkconfig"))
        .expect("ESP32 generated sdkconfig");
    assert!(!main.contains("esp_log_level_set("));
    for required in [
        "CONFIG_LOG_DEFAULT_LEVEL_NONE=y",
        "CONFIG_LOG_MAXIMUM_EQUALS_DEFAULT=y",
        "CONFIG_LOG_TAG_LEVEL_IMPL_NONE=y",
    ] {
        assert!(defaults.contains(required));
        assert!(generated.contains(required));
    }
    assert!(defaults.contains("CONFIG_LOG_DYNAMIC_LEVEL_CONTROL=n"));
    assert!(generated.contains("# CONFIG_LOG_DYNAMIC_LEVEL_CONTROL is not set"));
}

#[test]
fn controller_main_stack_covers_controller_owned_storage_restore() {
    let defaults = fs::read_to_string(workspace_file(
        "firmware/esp32s3_controller/sdkconfig.defaults",
    ))
    .expect("ESP32 sdkconfig defaults");
    let generated = fs::read_to_string(workspace_file("firmware/esp32s3_controller/sdkconfig"))
        .expect("ESP32 generated sdkconfig");
    for config in [&defaults, &generated] {
        assert!(config.contains("CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192"));
    }
}

#[test]
fn event_capable_hidden_transport_stays_attached_after_sync_workers() {
    let source = fs::read_to_string(workspace_file("src/port_bus.rs")).expect("bus source");
    assert!(source.contains("!self.events_enabled"));
    assert!(source.contains("An event-capable HID session owns a long-lived reader"));
}

#[test]
fn desktop_runtime_state_uses_event_drain_instead_of_periodic_polling() {
    let main = fs::read_to_string(workspace_file("src/main.rs")).expect("desktop source");
    let sync =
        fs::read_to_string(workspace_file("src/device_sync.rs")).expect("device sync source");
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
    let storage = fs::read_to_string(workspace_file("src/runtime_storage.rs"))
        .expect("runtime storage source");
    assert!(source.contains("OnceLock"));
    assert!(!source.contains("save_index"));
    assert!(!source.contains("fs::create_dir_all"));
    assert!(!storage.contains("create_dir_all"));
    assert!(!storage.contains("remove_dir_all(&root"));
}
