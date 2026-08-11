#[test]
fn composite_artifacts_keep_pm1_and_add_optional_input_interfaces() {
    let descriptor = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/usb_descriptors.c")
        .expect("descriptor source");
    let xinput_descriptor =
        std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/xinput_descriptors.c")
            .expect("XInput descriptor source");
    assert!(descriptor.contains("hid_report_desc_mi01[187]"));
    assert!(descriptor.contains("hid_report_desc_mi02[63]"));
    assert!(xinput_descriptor.contains("pm_ms_os_10_compat_id_descriptor"));

    let bridge =
        std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/main.c").expect("bridge source");
    assert!(bridge.contains("MOUSE_FLAG_JOYSTICK"));
    assert!(bridge.contains("xinput_device_submit"));
    assert!(bridge.contains("xinput_output_service_stale"));
    assert!(bridge.contains("PM_GAMEPAD_FRAME_SYNC"));
    assert!(!bridge.contains("ITF_NUM_GAMEPAD"));

    let controller = std::fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp")
        .expect("controller source");
    assert!(controller.contains("strcmp(key, \"CTX\")"));
    assert!(controller.contains("strcmp(key, \"INPUT_MODE\")"));
    assert!(controller.contains("OP_CONTEXT_SELECT"));
    assert!(controller.contains("OP_INPUT_MODE_SELECT"));
    assert!(!controller.contains("SET ACTIVE_GAME"));
    assert!(controller.contains("active_apex"));
    assert!(controller.contains("active_rust"));
}

#[test]
fn permanent_composite_keeps_all_four_functions_across_mode_changes() {
    let header = std::fs::read_to_string(
        "firmware/rp2040_mouse_bridge/src/usb_descriptors.h",
    )
    .expect("composite interface header");
    let xinput = std::fs::read_to_string(
        "firmware/rp2040_mouse_bridge/src/xinput_descriptors.c",
    )
    .expect("XInput descriptor source");
    assert!(header.contains("ITF_NUM_MOUSE"));
    assert!(header.contains("ITF_NUM_VENDOR"));
    assert!(header.contains("ITF_NUM_KEYBOARD"));
    assert!(header.contains("ITF_NUM_XINPUT_CONTROL"));
    assert!(header.contains("ITF_NUM_XINPUT_SECURITY"));
    assert!(xinput.contains("XUSB10"));
}

#[test]
fn hidden_channel_selector_still_targets_only_pm1_vendor_usage() {
    let source = std::fs::read_to_string("src/port_bus.rs").expect("desktop transport source");
    assert!(source.contains("device.usage_page() == 0xFF00"));
    assert!(source.contains("device.usage() == 0x0002"));
    assert!(source.contains("is_target_rp2040_bridge"));
}
