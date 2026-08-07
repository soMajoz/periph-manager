use periph_manager::game_context::{GameId, InputMode};

#[test]
fn game_and_input_tokens_are_canonical() {
    assert_eq!(GameId::parse("RUST"), Some(GameId::Rust));
    assert_eq!(GameId::parse("apex"), Some(GameId::Apex));
    assert_eq!(InputMode::parse("JOYSTICK"), Some(InputMode::Joystick));
    assert_eq!(InputMode::Mouse.as_wire(), "MOUSE");
}

#[test]
fn rp2040_keeps_pm1_before_new_interfaces() {
    let source = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/usb_descriptors.h")
        .expect("RP2040 descriptor header should be readable");
    assert!(source.contains("ITF_NUM_MOUSE = 0"));
    assert!(source.contains("ITF_NUM_VENDOR = 1"));
    assert!(source.contains("ITF_NUM_KEYBOARD = 2"));
    assert!(source.contains("ITF_NUM_GAMEPAD = 3"));
    assert!(source.contains("EPNUM_VENDOR_OUT 0x02"));
    assert!(source.contains("EPNUM_VENDOR_IN") && source.contains("0x82"));
}

#[test]
fn controller_commands_are_explicit() {
    assert_eq!(format!("SET ACTIVE_GAME {}", GameId::Apex.as_wire()), "SET ACTIVE_GAME APEX");
    assert_eq!(format!("SET INPUT_MODE {}", InputMode::Joystick.as_wire()), "SET INPUT_MODE JOYSTICK");
}

#[test]
fn new_interfaces_have_unique_interrupt_in_endpoints() {
    let source = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/usb_descriptors.h")
        .expect("RP2040 descriptor header should be readable");
    for endpoint in [
        "EPNUM_MOUSE   0x81",
        "EPNUM_VENDOR_IN",
        "EPNUM_KEYBOARD 0x83",
        "EPNUM_GAMEPAD 0x84",
    ] {
        assert!(source.contains(endpoint), "missing {endpoint}");
    }
}

#[test]
fn event_transport_queue_can_hold_a_maximum_pm1_event() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp")
        .expect("ESP32 controller source should be readable");
    assert!(source.contains("RP_EVENT_QUEUE_LENGTH = 32"));
    assert!(source.contains("xQueueCreate(RP_EVENT_QUEUE_LENGTH, sizeof(ResponseFragment))"));
    assert!(source.contains("bool prefer_event = false;"));
}

#[test]
fn bridge_drops_stale_output_when_input_mode_changes() {
    let source = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/main.c")
        .expect("RP2040 bridge source should be readable");
    assert!(source.contains("output_mode_known"));
    assert!(source.contains("output_mode_joystick != joystick"));
    assert!(source.contains("queue_read = queue_write"));
    assert!(source.contains("has_pending_event = false"));
}

#[test]
fn joystick_mode_uses_standard_gamepad_report_and_maps_mouse_direction() {
    let descriptors = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/usb_descriptors.c")
        .expect("RP2040 descriptor source should be readable");
    let descriptor_header = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/usb_descriptors.h")
        .expect("RP2040 descriptor header should be readable");
    let bridge = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/main.c")
        .expect("RP2040 bridge source should be readable");

    assert!(descriptors.contains("TUD_HID_REPORT_DESC_GAMEPAD()"));
    assert!(descriptor_header.contains("CFG_TUD_HID_EP_BUFSIZE_GAMEPAD  11"));
    assert!(bridge.contains("joystick_axis_from_delta"));
    assert!(bridge.contains("delta > 0 ? 127 : (delta < 0 ? -127 : 0)"));
    assert!(bridge.contains("gamepad[2] = (uint8_t)x"));
    assert!(bridge.contains("gamepad[3] = (uint8_t)y"));
    assert!(bridge.contains("JOYSTICK_REPORT_INTERVAL_MS = 1"));
    assert!(bridge.contains("JOYSTICK_IDLE_TIMEOUT_MS = 50"));
    assert!(bridge.contains("joystick_last_report_ms"));
    assert!(bridge.contains("send_gamepad_report(0, 0, joystick_hold_buttons)"));
    assert!(bridge.contains("joystick_mouse_report_sent"));
    assert!(bridge.contains("flush_mouse_event_report(&pending_event)"));
    assert!(bridge.contains("JOYSTICK_IDLE_TIMEOUT_MS"));
}
