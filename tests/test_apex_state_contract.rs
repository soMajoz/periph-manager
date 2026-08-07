use periph_manager::apex_state::{ApexResolution, ApexSettings};
use periph_manager::device_state::DeviceArchiveV2;
use periph_manager::game_context::ProtocolContext;

#[test]
fn protocol_context_is_numeric_and_not_game_named() {
    assert_eq!(ProtocolContext::Secondary.wire_id(), 1);
    assert_eq!(ProtocolContext::parse_wire_id("1"), Some(ProtocolContext::Secondary));
    assert!(ProtocolContext::parse_wire_id("APEX").is_none());
}

#[test]
fn apex_defaults_do_not_construct_a_rust_profile_or_tremor() {
    let settings = ApexSettings::default();
    assert_eq!(settings.resolution, ApexResolution::R1920x1080);
    assert!(!settings.jitter_enabled);
    assert_eq!(settings.x1_bind, "Mouse 4");
    assert_eq!(settings.x2_bind, "Mouse 5");
}

#[test]
fn legacy_archive_is_migrated_to_primary_context_only() {
    let legacy = serde_json::json!({
        "format_version": 1,
        "created_at_utc": "2026-08-07T00:00:00Z",
        "control_state": {},
        "macro_vault": {"index_pvault": null, "pack_files": []}
    });
    let archive = DeviceArchiveV2::decode(&serde_json::to_vec(&legacy).unwrap()).unwrap();
    assert_eq!(archive.context, ProtocolContext::Primary);
    assert!(archive.apex_settings.is_none());
}
