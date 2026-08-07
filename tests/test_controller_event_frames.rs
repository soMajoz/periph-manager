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
