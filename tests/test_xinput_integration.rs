use std::fs;
use std::path::PathBuf;

fn workspace_file(relative: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join(relative)
}

#[test]
fn portable_two_chip_simulation_links_the_production_components() {
    let cmake = fs::read_to_string(workspace_file("firmware/common/CMakeLists.txt"))
        .expect("portable CMake file");
    let integration = fs::read_to_string(workspace_file(
        "firmware/common/tests/test_xinput_integration.cpp",
    ))
    .expect("executable two-chip simulation");

    for production_source in [
        "pm_gamepad_state.c",
        "pm_gamepad_link.c",
        "pm_gamepad_mapping.c",
        "../esp32s3_controller/main/gamepad_runtime.cpp",
        "../rp2040_mouse_bridge/src/xinput_output.c",
    ] {
        assert!(
            cmake.contains(production_source),
            "missing {production_source}"
        );
    }
    assert!(cmake.contains("add_test(NAME xinput_integration"));
    for scenario in [
        "mapping_mutate",
        "set_mode",
        "on_keyboard",
        "on_mouse",
        "deliver_d5",
        "service_stale",
        "UINT16_MAX",
        "3600000U",
    ] {
        assert!(
            integration.contains(scenario),
            "missing scenario {scenario}"
        );
    }
}

#[test]
fn production_d5_and_xinput_shapes_stay_exact() {
    let link = fs::read_to_string(workspace_file("firmware/common/pm_gamepad_link.h"))
        .expect("D5 protocol header");
    let state = fs::read_to_string(workspace_file("firmware/common/pm_gamepad_state.h"))
        .expect("XInput state header");
    assert!(link.contains("PM_GAMEPAD_FRAME_SYNC = 0xD5"));
    assert!(link.contains("PM_GAMEPAD_FRAME_SIZE = 20"));
    assert!(link.contains("PM_GAMEPAD_FRAME_FLAG_NEUTRAL_BARRIER = 0x01"));
    assert!(state.contains("uint8_t reserved[6]"));
}
