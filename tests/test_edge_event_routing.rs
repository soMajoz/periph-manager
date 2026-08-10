use periph_manager::controller_events::{parse_event_line, ControllerEvent};
use periph_manager::game_context::ProtocolContext;

#[test]
fn apex_runtime_event_is_controller_owned() {
    let event = parse_event_line(
        "PM1 EVENT boot=4 seq=9 type=runtime mode=change ctx=1 enabled=1 streaming=0 active_b64= crouch=0 k_crouch=0 k_ads=0 phase=2 jitter=1 armor_armed=0 lmb=1 rmb=0 shift=0 e=0 space=1 w=0 keys_released=0",
    ).unwrap();
    match event {
        ControllerEvent::ApexRuntime(runtime) => {
            assert_eq!(runtime.context, ProtocolContext::Secondary);
            assert_eq!(runtime.phase, 2);
            assert!(runtime.jitter);
            assert!(!runtime.keys_released);
        }
        other => panic!("unexpected event: {other:?}"),
    }
}

#[test]
fn physical_hid_marks_runtime_only_for_visible_state_edges() {
    let bridge = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/main.cpp",
    )
    .unwrap();
    let apex = std::fs::read_to_string(
        "firmware/esp32s3_controller/main/apex_runtime.cpp",
    )
    .unwrap();

    assert!(bridge.contains("rust_runtime_visible_state_changed(before, after)"));
    assert!(bridge.contains("apex_runtime_has_runtime_change()"));
    assert!(!bridge.contains(
        "profile_runtime_on_keyboard_binding(label, pressed);\n    }\n    if (pressed)"
    ));
    assert!(apex.contains("Coordinates and stationary-report accounting belong to the 1000 Hz HID"));
}
