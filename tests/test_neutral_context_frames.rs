use periph_manager::controller_events::parse_event_line;
use periph_manager::game_context::ProtocolContext;
use periph_manager::port_bus::{format_context_command, parse_parameter_key};

#[test]
fn neutral_context_frames_round_trip_without_game_names() {
    assert_eq!(format_context_command(ProtocolContext::Secondary), "SET CTX 1");
    let event = parse_event_line(
        "PM1 EVENT boot=8 seq=4 type=runtime mode=change ctx=1 enabled=1 streaming=0 active_b64=U0FS crouch=0 k_crouch=0 k_ads=0",
    )
    .unwrap();
    assert_eq!(event.context(), Some(ProtocolContext::Secondary));
}

#[test]
fn neutral_parameter_frames_reject_named_game_keys() {
    assert!(parse_parameter_key("c1.f07").is_ok());
    assert!(parse_parameter_key("apex_jitter").is_err());
}
