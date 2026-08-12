use eframe::egui::{pos2, vec2, Context, RawInput, Rect};
use periph_manager::gamepad_binder::{
    render_gamepad_binder, GamepadBinderAction, GamepadBinderMode, GamepadBinderState,
};
use periph_manager::gamepad_geometry::GamepadGeometry;
use periph_manager::gamepad_mapping::{
    GamepadMappingEntry, GamepadMappingSnapshot, GamepadMutationOperation, SourceId, TargetId,
};

fn snapshot(revision: u32, pairs: &[(u8, u16)]) -> GamepadMappingSnapshot {
    GamepadMappingSnapshot {
        version: 2,
        revision,
        entries: pairs
            .iter()
            .map(|(target, source)| GamepadMappingEntry {
                target: TargetId::new(*target).unwrap(),
                source: SourceId::new(*source).unwrap(),
            })
            .collect(),
        sensitivity_q8_8: 256,
        deadzone: 2048,
        curve_q8_8: 256,
        radial_max: 32767,
        flags: 0,
        inventory_mouse_targets: [1, 2, 0, 0, 0, 0, 0, 0],
    }
}

#[test]
fn inventory_tab_mapping_accepts_only_mouse_buttons_and_stays_independent() {
    let mut state = GamepadBinderState::default();
    state.open(Some(snapshot(30, &[(8, 0x0101)])));
    state.set_mode(GamepadBinderMode::Inventory);
    state.select_target(TargetId::new(3).unwrap());
    let (token, target) = match state.begin_capture().unwrap() {
        GamepadBinderAction::BeginCapture { token, target } => (token, target),
        _ => unreachable!(),
    };
    assert!(state.accept_capture(token, SourceId::new(0x0004).unwrap(), target));
    assert!(state.last_error().unwrap().contains("mouse buttons"));

    let token = match state.begin_capture().unwrap() {
        GamepadBinderAction::BeginCapture { token, .. } => token,
        _ => unreachable!(),
    };
    assert!(state.accept_capture(token, SourceId::new(0x0104).unwrap(), target));
    let mutation = match state.apply_candidate().unwrap() {
        GamepadBinderAction::Mutate(mutation) => mutation,
        _ => unreachable!(),
    };
    assert_eq!(mutation.operation, GamepadMutationOperation::SetInventoryMouse);
    assert_eq!(mutation.target.unwrap().get(), 3);
    assert_eq!(mutation.source.unwrap().get(), 0x0104);
}

#[test]
fn open_select_capture_review_and_confirmation_are_controller_owned() {
    let mut state = GamepadBinderState::default();
    state.open(Some(snapshot(7, &[(1, 0x0004)])));
    assert!(state.is_open());
    state.select_target(TargetId::new(2).unwrap());

    let action = state.begin_capture().unwrap();
    let (token, target) = match action {
        GamepadBinderAction::BeginCapture { token, target } => (token, target),
        other => panic!("unexpected action: {other:?}"),
    };
    assert_ne!(token, 0);
    assert_eq!(target.get(), 2);
    assert!(!state.accept_capture(token + 1, SourceId::new(0x0101).unwrap(), target));
    assert!(state.accept_capture(token, SourceId::new(0x0101).unwrap(), target));
    assert!(!state.candidate_is_duplicate());

    let action = state.apply_candidate().unwrap();
    match action {
        GamepadBinderAction::Mutate(mutation) => {
            assert_eq!(mutation.expected_revision, 7);
            assert_eq!(mutation.operation, GamepadMutationOperation::Add);
            assert_eq!(mutation.target.unwrap().get(), 2);
            assert_eq!(mutation.source.unwrap().get(), 0x0101);
        }
        other => panic!("unexpected action: {other:?}"),
    }
    assert_eq!(state.pending_revision(), Some(8));
    assert_eq!(state.confirmed().unwrap().revision, 7);

    state.accept_confirmed(snapshot(8, &[(1, 0x0004), (2, 0x0101)]));
    assert_eq!(state.pending_revision(), None);
    assert_eq!(state.confirmed().unwrap().revision, 8);
    assert!(!state.accept_confirmed(snapshot(7, &[(1, 0x0004)])));
    assert_eq!(state.confirmed().unwrap().revision, 8);
    assert_eq!(state.close(), GamepadBinderAction::Close);
    assert!(!state.is_open());
}

#[test]
fn duplicate_rejection_timeout_and_event_gap_preserve_confirmed_sources() {
    let initial = snapshot(12, &[(1, 0x0004), (1, 0x0101)]);
    let mut state = GamepadBinderState::default();
    state.open(Some(initial.clone()));
    state.select_target(TargetId::new(1).unwrap());

    let begin = state.begin_capture().unwrap();
    let token = match begin {
        GamepadBinderAction::BeginCapture { token, .. } => token,
        _ => unreachable!(),
    };
    assert!(state.accept_capture(
        token,
        SourceId::new(0x0004).unwrap(),
        TargetId::new(1).unwrap(),
    ));
    assert!(state.candidate_is_duplicate());
    assert!(state.apply_candidate().is_err());
    state.reject_pending("test replacement rejection");
    assert_eq!(state.confirmed(), Some(&initial));

    let action = state.remove_source(SourceId::new(0x0101).unwrap()).unwrap();
    assert!(matches!(action, GamepadBinderAction::Mutate(_)));
    state.reject_pending("stale revision");
    assert_eq!(state.confirmed(), Some(&initial));
    assert!(state.last_error().unwrap().contains("stale"));

    let action = state.clear_selected().unwrap();
    assert!(matches!(action, GamepadBinderAction::Mutate(_)));
    state.mark_timeout("confirmation timeout");
    assert_eq!(state.confirmed(), Some(&initial));

    assert_eq!(state.mark_event_gap(), GamepadBinderAction::Refresh);
    assert_eq!(state.confirmed(), Some(&initial));
    assert!(!state.is_fresh());
    assert!(state.clear_selected().is_err());
    state.accept_confirmed(snapshot(13, &[(1, 0x0004)]));
    assert!(state.is_fresh());

    state.replace_session();
    assert!(state.confirmed().is_none());
}

#[test]
fn remove_clear_reset_and_map_all_are_deterministic() {
    let geometry = GamepadGeometry::load_embedded().unwrap();
    let mut state = GamepadBinderState::default();
    state.open(Some(snapshot(20, &[(1, 0x0004)])));
    state.select_target(TargetId::new(1).unwrap());

    let reset = state.reset_defaults().unwrap();
    match reset {
        GamepadBinderAction::Mutate(mutation) => {
            assert_eq!(mutation.operation, GamepadMutationOperation::ResetDefaults)
        }
        _ => unreachable!(),
    }
    state.reject_pending("test reset rejection");

    state.start_map_all(&geometry);
    assert_eq!(
        state.map_all_target().unwrap().get(),
        geometry.focus_order[0]
    );
    state.map_all_skip();
    assert_eq!(
        state.map_all_target().unwrap().get(),
        geometry.focus_order[1]
    );
    state.map_all_back();
    assert_eq!(
        state.map_all_target().unwrap().get(),
        geometry.focus_order[0]
    );
    let first = state.map_all_target().unwrap();
    let begin = state.begin_capture().unwrap();
    let token = match begin {
        GamepadBinderAction::BeginCapture { token, target } => {
            assert_eq!(target, first);
            token
        }
        _ => unreachable!(),
    };
    assert!(!state.accept_capture(
        token,
        SourceId::new(0x0005).unwrap(),
        TargetId::new(2).unwrap(),
    ));
    assert!(state.accept_capture(token, SourceId::new(0x0005).unwrap(), first));
    assert!(matches!(
        state.apply_candidate().unwrap(),
        GamepadBinderAction::Mutate(_)
    ));
    state.accept_confirmed(snapshot(21, &[(1, 0x0004), (1, 0x0005)]));
    assert_eq!(
        state.map_all_target().unwrap().get(),
        geometry.focus_order[1]
    );
    for _ in 0..geometry.focus_order.len() {
        state.map_all_skip();
    }
    assert!(state.map_all_target().is_none());
    assert!(state.map_all_finished());
    state.cancel_map_all();
    assert!(!state.map_all_finished());
}

#[test]
fn right_stick_mouse_look_is_an_explicit_idempotent_assignment() {
    let mut state = GamepadBinderState::default();
    state.open(Some(snapshot(12, &[(26, 0x0301)])));

    assert!(state.use_mouse_look().unwrap().is_none());
    assert_eq!(state.selected_target().unwrap().get(), 1);

    let without_mouse = snapshot(13, &[]);
    state.open(Some(without_mouse));
    match state.use_mouse_look().unwrap() {
        Some(GamepadBinderAction::Mutate(mutation)) => {
            assert_eq!(mutation.operation, GamepadMutationOperation::ReplaceTarget);
            assert_eq!(mutation.target.unwrap().get(), 26);
            assert_eq!(mutation.source.unwrap().get(), 0x0301);
        }
        other => panic!("expected explicit mouse-look mutation, got {other:?}"),
    }

    state.select_target(TargetId::new(26).unwrap());
    assert!(state.begin_capture().is_err());
}

#[test]
fn renderer_uses_the_full_viewport_without_overflow_or_leader_lines() {
    let geometry = GamepadGeometry::load_embedded().unwrap();
    for (width, height) in [(800.0, 600.0), (1024.0, 640.0)] {
        let viewport = Rect::from_min_size(pos2(0.0, 0.0), vec2(width, height));
        let context = Context::default();
        let mut state = GamepadBinderState::default();
        state.open(Some(snapshot(1, &[])));
        let _ = context.run(
            RawInput {
                screen_rect: Some(viewport),
                ..Default::default()
            },
            |ctx| {
                let actions = render_gamepad_binder(ctx, &mut state, &geometry);
                assert!(actions.is_empty());
            },
        );
        let layout = state.last_layout().expect("renderer layout");
        assert_eq!(layout.modal_rect, viewport);
        assert!(layout.modal_rect.contains_rect(layout.art_rect));
        assert!(layout.modal_rect.contains_rect(layout.panel_rect));
        assert!((layout.art_rect.center().y - layout.art_region.center().y).abs() < 1.0);
        assert!(!layout.horizontal_scrollbar);
        assert_eq!(layout.leader_line_count, 0);
        assert_eq!(layout.target_hit_rects.len(), 26);
        assert_eq!(
            layout.selected_layer.as_deref(),
            Some(geometry.control(1).unwrap().layer.as_str())
        );
        for rect in layout.target_hit_rects.values() {
            assert!(layout.modal_rect.contains_rect(*rect));
            assert!(rect.width() >= 32.0);
            assert!(rect.height() >= 32.0);
        }
    }
}
