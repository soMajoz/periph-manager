use base64::engine::general_purpose::STANDARD;
use base64::Engine;
use periph_manager::controller_events::{parse_event_line, ControllerEvent};
use periph_manager::game_context::{GameId, InputMode};

#[test]
fn runtime_event_carries_game_and_input_mode() {
    let event = parse_event_line(
        "PM1 EVENT boot=7 seq=9 type=runtime mode=change game=apex input=joystick enabled=1 streaming=0 active_b64=U0FS crouch=0 k_crouch=0 k_ads=0",
    )
    .unwrap();
    match event {
        ControllerEvent::Runtime(runtime) => {
            assert_eq!(runtime.game, Some(GameId::Apex));
            assert_eq!(runtime.input_mode, Some(InputMode::Joystick));
        }
        other => panic!("unexpected event: {other:?}"),
    }
}

#[test]
fn game_change_ack_and_runtime_event_use_the_same_wire_value() {
    let ack = "PM1 PARAM_OK active_game APEX";
    let runtime = parse_event_line(
        "PM1 EVENT boot=2 seq=4 type=runtime mode=change game=apex input=mouse enabled=1 streaming=0 active_b64=TU03 crouch=0 k_crouch=0 k_ads=0",
    )
    .unwrap();
    assert!(ack.ends_with(GameId::Apex.as_wire()));
    match runtime {
        ControllerEvent::Runtime(runtime) => assert_eq!(runtime.game, Some(GameId::Apex)),
        other => panic!("unexpected event: {other:?}"),
    }
}

#[test]
fn expanded_host_event_keeps_legacy_values_readable() {
    let event = parse_event_line(
        "PM1 EVENT boot=3 seq=9 type=host ready=1 active=1 addr=2 iface=1 buttons=8 events=42 kbd_active=1 kbd_addr=3 kbd_iface=0 kbd_reports=17 attaches=2 detaches=1 open_fail=0 start_fail=0 transfer_err=0 mouse_reports=9001 mouse_q_drop=0 keyboard_q_drop=0 mouse_q_high=4 keyboard_q_high=2 unsupported_reports=0 unsupported_ifaces=1 max_age_us=742 reset_reason=1 heap_int=120000 heap_int_largest=64000 heap_dma=98000 heap_ext=8380000",
    )
    .unwrap();
    match event {
        ControllerEvent::Host(host) => {
            assert!(host.ready);
            assert!(host.mouse_active);
            assert_eq!(host.address, 2);
            assert_eq!(host.interface_number, 1);
            assert_eq!(host.button_count, 8);
            assert_eq!(host.event_count, 42);
            assert_eq!(host.internal_heap_bytes, 120_000);
            assert_eq!(host.largest_internal_block_bytes, 64_000);
            assert_eq!(host.dma_heap_bytes, 98_000);
            assert_eq!(host.external_heap_bytes, 8_380_000);
        }
        other => panic!("unexpected event: {other:?}"),
    }
}

#[test]
fn host_heap_fields_reject_negative_and_overflowing_values() {
    let prefix =
        "PM1 EVENT boot=3 seq=9 type=host ready=1 active=1 addr=2 iface=1 buttons=8 events=42";
    assert!(parse_event_line(&format!(
        "{prefix} heap_int=-1 heap_int_largest=1 heap_dma=1 heap_ext=1"
    ))
    .is_err());
    assert!(parse_event_line(&format!(
        "{prefix} heap_int=4294967296 heap_int_largest=1 heap_dma=1 heap_ext=1"
    ))
    .is_err());
}

#[test]
fn firmware_host_status_exposes_overload_and_lifecycle_diagnostics() {
    let source =
        std::fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp").unwrap();
    for token in [
        "attaches=%",
        "detaches=%",
        "open_fail=%",
        "start_fail=%",
        "transfer_err=%",
        "transfer_recover_ok=%",
        "transfer_recover_fail=%",
        "mouse_reports=%",
        "mouse_q_drop=%",
        "keyboard_q_drop=%",
        "mouse_q_high=%",
        "keyboard_q_high=%",
        "kbd_sources=%",
        "unsupported_reports=%",
        "unsupported_ifaces=%",
        "max_age_us=%",
        "boot_recovery=%",
        "boot_retries=%",
        "boot_recovery_fail=%",
        "kbd_led=%",
        "kbd_led_out=%",
        "kbd_led_rx=%",
        "kbd_led_ok=%",
        "kbd_led_fail=%",
        "reset_reason=%",
        "heap_int=%",
        "heap_int_largest=%",
        "heap_dma=%",
        "heap_ext=%",
    ] {
        assert!(source.contains(token), "missing diagnostic token {token}");
    }
}

#[test]
fn mapping_and_target_aware_capture_events_decode_opaque_numeric_fields() {
    let mut payload = vec![2];
    payload.extend_from_slice(&17_u32.to_le_bytes());
    payload.push(1);
    payload.push(1);
    payload.extend_from_slice(&0x0004_u16.to_le_bytes());
    payload.extend_from_slice(&256_u16.to_le_bytes());
    payload.extend_from_slice(&2048_u16.to_le_bytes());
    payload.extend_from_slice(&256_u16.to_le_bytes());
    payload.extend_from_slice(&32767_u16.to_le_bytes());
    payload.extend_from_slice(&[0, 0]);
    payload.extend_from_slice(&[1, 2, 0, 0, 0, 0, 0, 0]);
    let line = format!(
        "PM1 EVENT boot=4 seq=8 type=ZL a=17 b={} d={}",
        crc32fast::hash(&payload),
        STANDARD.encode(&payload),
    );

    match parse_event_line(&line).unwrap() {
        ControllerEvent::GamepadMapping(event) => {
            assert_eq!(event.snapshot.revision, 17);
            assert_eq!(event.snapshot.entries[0].target.get(), 1);
            assert_eq!(event.snapshot.entries[0].source.get(), 4);
        }
        other => panic!("unexpected event: {other:?}"),
    }

    match parse_event_line("PM1 EVENT boot=4 seq=9 type=ZG a=77 b=260 c=6 d=").unwrap() {
        ControllerEvent::GamepadCapture(event) => {
            assert_eq!(event.token, 77);
            assert_eq!(event.source.get(), 260);
            assert_eq!(event.target.get(), 6);
        }
        other => panic!("unexpected event: {other:?}"),
    }
}
