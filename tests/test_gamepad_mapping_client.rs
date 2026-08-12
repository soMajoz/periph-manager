use base64::engine::general_purpose::STANDARD;
use base64::Engine;
use periph_manager::gamepad_mapping::{
    decode_mapping_response, source_label, target_label, GamepadMappingModel,
    GamepadMappingSnapshot, GamepadMutation, MappingConfirmation, SourceId, TargetId,
};

fn payload(revision: u32, count: u8) -> Vec<u8> {
    let mut bytes = Vec::with_capacity(16 + count as usize * 3);
    bytes.push(1);
    bytes.extend_from_slice(&revision.to_le_bytes());
    bytes.push(count);
    for index in 0..count {
        bytes.push(index % 26 + 1);
        let source = if index % 2 == 0 {
            0x0004 + u16::from(index % 32)
        } else {
            0x0101 + u16::from(index % 8)
        };
        bytes.extend_from_slice(&source.to_le_bytes());
    }
    bytes.extend_from_slice(&256_u16.to_le_bytes());
    bytes.extend_from_slice(&2048_u16.to_le_bytes());
    bytes.extend_from_slice(&256_u16.to_le_bytes());
    bytes.extend_from_slice(&32767_u16.to_le_bytes());
    bytes.push(0);
    bytes.push(0);
    bytes
}

fn response(bytes: &[u8]) -> String {
    format!(
        "PM1 ZJ {} {} {}",
        u32::from_le_bytes(bytes[1..5].try_into().unwrap()),
        crc32fast::hash(bytes),
        STANDARD.encode(bytes),
    )
}

#[test]
fn decodes_the_real_maximum_snapshot_and_rejects_corruption() {
    let maximum = payload(0x1234_5678, 64);
    assert_eq!(maximum.len(), 208);
    let snapshot = decode_mapping_response(&response(&maximum)).unwrap();
    assert_eq!(snapshot.version, 1);
    assert_eq!(snapshot.revision, 0x1234_5678);
    assert_eq!(snapshot.entries.len(), 64);
    assert_eq!(snapshot.sensitivity_q8_8, 256);
    assert_eq!(snapshot.radial_max, 32767);

    let mut bad_crc = response(&maximum);
    let checksum = crc32fast::hash(&maximum);
    bad_crc = bad_crc.replace(&checksum.to_string(), &(checksum ^ 1).to_string());
    assert!(decode_mapping_response(&bad_crc).is_err());

    let mut bad_version = maximum.clone();
    bad_version[0] = 2;
    assert!(decode_mapping_response(&response(&bad_version)).is_err());

    let too_many = payload(7, 65);
    assert!(decode_mapping_response(&response(&too_many)).is_err());
    assert!(decode_mapping_response("PM1 ZJ 7 0 !!!").is_err());
}

#[test]
fn correspondence_labels_are_local_while_commands_remain_numeric() {
    assert_eq!(target_label(TargetId::new(1).unwrap()), "A");
    assert_eq!(
        target_label(TargetId::new(26).unwrap()),
        "Right stick · Mouse X/Y"
    );
    assert_eq!(source_label(SourceId::new(0x0004).unwrap()), "Keyboard A");
    assert_eq!(source_label(SourceId::new(0x0104).unwrap()), "Mouse 4");
    assert_eq!(source_label(SourceId::new(0x0301).unwrap()), "Mouse X/Y");

    let mutation = GamepadMutation::add(
        41,
        TargetId::new(1).unwrap(),
        SourceId::new(0x0004).unwrap(),
    );
    assert_eq!(mutation.command(), "ZK 41 0 1 4");
    assert!(!mutation.command().contains("Keyboard"));
}

#[test]
fn confirmed_model_keeps_visible_state_during_timeout_gap_and_rejection() {
    let first = GamepadMappingSnapshot::decode_payload(&payload(7, 2)).unwrap();
    let second = GamepadMappingSnapshot::decode_payload(&payload(8, 3)).unwrap();
    let mut model = GamepadMappingModel::default();

    assert!(model.accept_snapshot(first.clone()));
    assert_eq!(model.confirmed(), Some(&first));
    assert_eq!(model.confirmation(), &MappingConfirmation::Confirmed(7));

    model.begin_mutation(7).unwrap();
    model.transient_timeout();
    assert_eq!(model.confirmed().unwrap().revision, 7);
    assert_eq!(model.confirmation(), &MappingConfirmation::Pending(8));

    model.reject_pending("stale revision");
    assert_eq!(model.confirmed().unwrap().revision, 7);
    assert!(matches!(
        model.confirmation(),
        MappingConfirmation::Rejected { .. }
    ));

    model.mark_event_gap();
    assert_eq!(model.confirmed().unwrap().revision, 7);
    assert!(model.needs_refresh());
    assert!(model.accept_snapshot(second.clone()));
    assert_eq!(model.confirmed(), Some(&second));
    assert!(!model.needs_refresh());

    model.replace_session();
    assert!(model.confirmed().is_none());
    let reconnect = GamepadMappingSnapshot::decode_payload(&payload(12, 1)).unwrap();
    assert!(model.accept_snapshot(reconnect.clone()));
    assert_eq!(model.confirmed(), Some(&reconnect));
}

#[test]
fn delayed_older_event_cannot_roll_back_a_newer_confirmation() {
    let current = GamepadMappingSnapshot::decode_payload(&payload(31, 2)).unwrap();
    let stale = GamepadMappingSnapshot::decode_payload(&payload(30, 1)).unwrap();
    let mut model = GamepadMappingModel::default();
    assert!(model.accept_snapshot(current.clone()));
    assert!(!model.accept_snapshot(stale));
    assert_eq!(model.confirmed(), Some(&current));
}

#[test]
fn duplicate_old_event_does_not_cancel_a_pending_mutation() {
    let current = GamepadMappingSnapshot::decode_payload(&payload(44, 2)).unwrap();
    let mut model = GamepadMappingModel::default();
    assert!(model.accept_snapshot(current.clone()));
    model.begin_mutation(44).unwrap();

    assert!(!model.accept_snapshot(current));
    assert_eq!(model.confirmation(), &MappingConfirmation::Pending(45));
    assert!(model.begin_mutation(44).is_err());
}

#[test]
fn stale_mutation_never_replaces_the_confirmed_snapshot() {
    let current = GamepadMappingSnapshot::decode_payload(&payload(19, 1)).unwrap();
    let mut model = GamepadMappingModel::default();
    model.accept_snapshot(current.clone());

    assert!(model.begin_mutation(18).is_err());
    assert_eq!(model.confirmed(), Some(&current));
    assert_eq!(model.confirmation(), &MappingConfirmation::Confirmed(19));
}

#[test]
fn replace_and_camera_tuning_commands_keep_the_opaque_numeric_wire_shape() {
    let target = TargetId::new(26).unwrap();
    let source = SourceId::new(0x0301).unwrap();
    assert_eq!(
        GamepadMutation::replace_target(9, target, source).command(),
        "ZK 9 6 26 769"
    );
    assert_eq!(
        GamepadMutation::set_sensitivity(10, 1024).command(),
        "ZK 10 4 0 1024"
    );
    assert_eq!(
        GamepadMutation::set_deadzone(11, 3000).command(),
        "ZK 11 5 0 3000"
    );
}
