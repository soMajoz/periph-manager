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
    assert!(source.contains("ITF_NUM_XINPUT_CONTROL = 3"));
    assert!(source.contains("ITF_NUM_XINPUT_SECURITY = 6"));
    assert!(source.contains("EPNUM_VENDOR_OUT 0x02"));
    assert!(source.contains("EPNUM_VENDOR_IN") && source.contains("0x82"));
}

#[test]
fn controller_command_opcodes_are_opaque() {
    assert_eq!(
        format!("RV {}", InputMode::Joystick.as_wire()),
        "RV JOYSTICK"
    );
    assert!(!format!("RV {}", InputMode::Joystick.as_wire()).contains("INPUT_MODE"));
}

#[test]
fn new_interfaces_have_unique_interrupt_in_endpoints() {
    let source = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/usb_descriptors.h")
        .expect("RP2040 descriptor header should be readable");
    for endpoint in [
        "EPNUM_MOUSE   0x81",
        "EPNUM_VENDOR_IN",
        "EPNUM_KEYBOARD 0x83",
        "EPNUM_XINPUT_IN 0x84",
        "EPNUM_XINPUT_PLUGIN_IN 0x87",
    ] {
        assert!(source.contains(endpoint), "missing {endpoint}");
    }
}

#[test]
fn event_transport_queue_can_hold_a_maximum_pm1_event() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp")
        .expect("ESP32 controller source should be readable");
    assert!(source.contains("RP_EVENT_QUEUE_LENGTH = 64"));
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
fn joystick_mode_uses_the_permanent_xinput_driver_instead_of_generic_hid() {
    let xinput = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/xinput_device.c")
        .expect("RP2040 XInput driver source should be readable");
    let bridge = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/main.c")
        .expect("RP2040 bridge source should be readable");

    assert!(xinput.contains("usbd_app_driver_get_cb"));
    assert!(xinput.contains("xinput_device_submit"));
    assert!(bridge.contains("xinput_device_submit(&report)"));
    assert!(!bridge.contains("tud_hid_n_report(ITF_NUM_GAMEPAD"));
}

#[test]
fn rp2040_routes_full_state_frames_to_xinput_and_removes_legacy_gamepad_queue() {
    let bridge = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/main.c")
        .expect("RP2040 bridge source should be readable");
    let device = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/xinput_device.c")
        .expect("RP2040 XInput device source should be readable");
    let aux = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/aux_interfaces.c")
        .expect("RP2040 auxiliary source should be readable");
    let aux_header = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/aux_interfaces.h")
        .expect("RP2040 auxiliary header should be readable");
    let descriptors = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/usb_descriptors.h")
        .expect("RP2040 descriptor header should be readable");
    let cmake = std::fs::read_to_string("firmware/rp2040_mouse_bridge/CMakeLists.txt")
        .expect("RP2040 CMake source should be readable");

    assert!(bridge.contains("pm_gamepad_parser_consume"));
    assert!(bridge.contains("xinput_output_accept"));
    assert!(bridge.contains("xinput_output_service_stale"));
    assert!(bridge.contains("if (xinput_output_service_stale(&xinput_output, now,"));
    assert!(bridge.contains("pm_gamepad_parser_init(&gamepad_parser);\n    }"));
    assert!(bridge.contains("xinput_device_submit"));
    assert!(bridge.contains("result == PM_GAMEPAD_PARSE_REJECTED"));
    assert!(bridge.contains("value == MOUSE_PACKET_START ||"));
    assert!(bridge.contains("value == KEYBOARD_PACKET_START"));
    assert!(device.contains("bool xinput_device_submit"));
    assert!(cmake.contains("../common/pm_gamepad_link.c"));
    assert!(cmake.contains("src/xinput_output.c"));
    assert!(!aux.contains("gamepad_reports"));
    assert!(!aux_header.contains("bridge_queue_gamepad_report"));
    assert!(!descriptors.contains("CFG_TUD_HID_EP_BUFSIZE_GAMEPAD"));
}
