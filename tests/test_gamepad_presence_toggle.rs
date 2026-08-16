use std::fs;

#[test]
fn joystick_presence_is_global_and_physical_toggle_persists_it() {
    let protocol = fs::read_to_string(
        "firmware/esp32s3_controller/main/state_protocol.cpp",
    )
    .expect("ESP state protocol source");
    let main = fs::read_to_string("firmware/esp32s3_controller/main/main.cpp")
        .expect("ESP controller source");

    let rust_keys = protocol
        .split("const char *const PARAM_KEYS[]")
        .nth(1)
        .and_then(|source| source.split("};").next())
        .expect("Rust parameter catalog");
    assert!(!rust_keys.contains("joystick_enabled"));
    assert!(protocol.contains("strcmp(key, JOYSTICK_ENABLED_KEY) == 0"));
    assert!(protocol.contains("GLOBAL_PARAMETER_GAME, JOYSTICK_ENABLED_KEY"));
    assert!(protocol.contains("state_protocol_store_joystick_enabled(bool enabled)"));
    assert!(main.contains("state_protocol_store_joystick_enabled(joystick_enabled)"));
}

#[test]
fn desktop_uses_the_same_settings_toggle_as_android() {
    let desktop = fs::read_to_string("src/main.rs").expect("desktop source");
    let android = fs::read_to_string(
        "android/app/src/main/java/com/periphmanager/android/ui/DashboardView.kt",
    )
    .expect("Android dashboard source");

    let settings = desktop
        .split("fn render_settings_page")
        .nth(1)
        .and_then(|source| source.split("fn render_console").next())
        .expect("desktop settings page");
    assert!(settings.contains("Virtual controller USB"));
    assert!(settings.contains("set_joystick_enabled(false)"));
    assert!(settings.contains("set_joystick_enabled(true)"));
    assert!(!desktop.contains("Joystick / XInput"));
    assert!(android.contains("segmentedToggleRow("));
    assert!(android.contains("\"joystick_enabled\""));
}
