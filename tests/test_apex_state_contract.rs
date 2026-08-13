use periph_manager::apex_state::{ApexGamepadJitterMode, ApexResolution, ApexSettings};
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
    assert_eq!(settings.jitter_stick_amplitude, 8_192);
    assert_eq!(settings.jitter_direction_ms, 20);
    assert_eq!(settings.jitter_radial_size_percent, 100);
    assert_eq!(settings.jitter_radial_inner_percent, 50);
    assert_eq!(settings.gamepad_jitter_mode, ApexGamepadJitterMode::SteamMouse);
    assert_eq!(settings.steam_mouse_amplitude, 10);
    assert_eq!(settings.steam_mouse_pulse_ms, 1);
    assert_eq!(settings.steam_rate_scale_percent, 100);
    assert_eq!(settings.x1_bind, "Mouse 4");
    assert_eq!(settings.x2_bind, "Mouse 5");
}

#[test]
fn complete_neutral_snapshot_populates_every_apex_bind() {
    let mut settings = ApexSettings::default();
    let bindings = [
        ("c1.f12", "Mouse 6"),
        ("c1.f13", "Mouse 7"),
        ("c1.f14", "Num Lock"),
        ("c1.f15", "Pause"),
        ("c1.f16", "Right Shift"),
        ("c1.f17", "F"),
        ("c1.f18", "Left Alt"),
        ("c1.f19", "S"),
        ("c1.f20", "Wheel Down"),
    ];
    for (key, value) in bindings {
        assert!(settings.apply_neutral_parameter(key, value));
    }
    assert_eq!(settings.x1_bind, "Mouse 6");
    assert_eq!(settings.x2_bind, "Mouse 7");
    assert_eq!(settings.caps_bind, "Num Lock");
    assert_eq!(settings.scroll_bind, "Pause");
    assert_eq!(settings.shift_bind, "Right Shift");
    assert_eq!(settings.e_bind, "F");
    assert_eq!(settings.space_bind, "Left Alt");
    assert_eq!(settings.w_bind, "S");
    assert_eq!(settings.wheel_up_bind, "Wheel Down");
    assert!(!settings.apply_neutral_parameter("c0.f12", "ignored"));
}

#[test]
fn neutral_apex_parameter_validation_rejects_invalid_controller_values() {
    let mut settings = ApexSettings::default();
    assert!(!settings.apply_neutral_parameter("c1.f06", "maybe"));
    assert!(settings.e_action_enabled);
    assert!(!settings.apply_neutral_parameter("c1.f21", "0"));
    assert_eq!(settings.armor_idle_ms, 20);
    assert!(!settings.apply_neutral_parameter("c1.f22", "3840x2160"));
    assert_eq!(settings.resolution, ApexResolution::R1920x1080);
    assert!(!settings.apply_neutral_parameter("c1.f23", "255"));
    assert!(!settings.apply_neutral_parameter("c1.f24", "81"));
    assert!(!settings.apply_neutral_parameter("c1.f25", "4"));
    assert!(!settings.apply_neutral_parameter("c1.f26", "96"));
    assert!(!settings.apply_neutral_parameter("c1.f27", "unknown"));
    assert!(!settings.apply_neutral_parameter("c1.f28", "0"));
    assert!(!settings.apply_neutral_parameter("c1.f29", "11"));
    assert!(!settings.apply_neutral_parameter("c1.f30", "401"));
    assert!(settings.apply_neutral_parameter("c1.f23", "4096"));
    assert!(settings.apply_neutral_parameter("c1.f24", "12"));
    assert!(settings.apply_neutral_parameter("c1.f25", "60"));
    assert!(settings.apply_neutral_parameter("c1.f26", "70"));
    assert!(settings.apply_neutral_parameter("c1.f27", "radial_stick"));
    assert!(settings.apply_neutral_parameter("c1.f28", "9"));
    assert!(settings.apply_neutral_parameter("c1.f29", "3"));
    assert!(settings.apply_neutral_parameter("c1.f30", "150"));
    assert_eq!(settings.jitter_stick_amplitude, 4_096);
    assert_eq!(settings.jitter_direction_ms, 12);
    assert_eq!(settings.jitter_radial_size_percent, 60);
    assert_eq!(settings.jitter_radial_inner_percent, 70);
    assert_eq!(settings.gamepad_jitter_mode, ApexGamepadJitterMode::RadialStick);
    assert_eq!(settings.steam_mouse_amplitude, 9);
    assert_eq!(settings.steam_mouse_pulse_ms, 3);
    assert_eq!(settings.steam_rate_scale_percent, 150);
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
    assert_eq!(archive.format_version, 3);
    assert_eq!(archive.context, ProtocolContext::Primary);
    assert!(archive.apex_settings.is_none());
    assert!(archive.gamepad_mapping_b64.is_none());
}
