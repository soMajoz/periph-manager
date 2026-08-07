#[test]
fn apex_page_does_not_mount_rust_profile_controls() {
    let source = std::fs::read_to_string("src/main.rs").unwrap();
    let apex_body = source
        .split("fn render_apex_page")
        .nth(1)
        .and_then(|body| body.split("fn render_settings_page").next())
        .unwrap_or("");
    assert!(!apex_body.contains("render_profiles"));
    assert!(!apex_body.contains("render_weapon_modules"));
    assert!(apex_body.contains("render_apex_actions"));
    assert!(apex_body.contains("render_apex_live_state"));
}

#[test]
fn apex_wire_keys_are_neutral() {
    let source = std::fs::read_to_string("src/main.rs").unwrap();
    assert!(!source.contains("S apex_"));
}

#[test]
fn apex_parameters_use_secondary_neutral_fields() {
    let source = std::fs::read_to_string("src/main.rs").unwrap();
    assert!(source.contains("ProtocolContext::Secondary.wire_id()"));
    assert!(source.contains("c{}.f{:02}"));
    let firmware = std::fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp").unwrap();
    for field in ["case 6: mapped = \"apex_e_action\"", "case 21: mapped = \"apex_armor_idle\"", "case 22: mapped = \"apex_resolution\""] {
        assert!(firmware.contains(field), "missing Apex field mapping: {field}");
    }
}
