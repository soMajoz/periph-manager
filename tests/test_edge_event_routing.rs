use periph_manager::device_sync::{DeviceSyncController, EdgeState};
use periph_manager::controller_events::{parse_event_line, ControllerEvent};
use periph_manager::game_context::ProtocolContext;

#[test]
fn repeated_key_reports_are_collapsed_to_edges() {
    let mut state = EdgeState::default();
    assert_eq!(state.transition(7, true), Some(true));
    assert_eq!(state.transition(7, true), None);
    assert_eq!(state.transition(7, false), Some(false));
}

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
fn key_edge_queue_does_not_toggle_local_runtime_state() {
    let mut sync = DeviceSyncController::new();
    sync.send_key_edge(7, true);
    sync.send_key_edge(7, true);
    assert_eq!(sync.pending_key_edge_count(), 1);
}
