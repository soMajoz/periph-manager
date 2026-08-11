use std::fs;

use periph_manager::device_state::{DeviceArchive, DeviceArchiveV2};

#[test]
fn firmware_freezes_opaque_mapping_wire_grammar_and_global_capture() {
    let source = fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp").unwrap();
    let header = fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.hpp").unwrap();
    assert!(source.contains("OP_GAMEPAD_SNAPSHOT[] = \"ZJ\""));
    assert!(source.contains("OP_GAMEPAD_MUTATE[] = \"ZK\""));
    assert!(source.contains("EVENT_GAMEPAD_MAPPING[] = \"ZL\""));
    assert!(source.contains("PM1 ZJ %"));
    assert!(source.contains("PM1 ZK %"));
    assert!(source.contains("type=%s a=%"));
    assert!(source.contains("CAPTURE_TIMEOUT_MS = 15000"));
    assert!(source.contains("capture.route == current_route"));
    assert!(header.contains("state_protocol_capture_physical_source(uint16_t source)"));
    assert!(source.contains("PM_GAMEPAD_SOURCE_MOUSE_XY"));
}

#[test]
fn accepted_mapping_is_applied_before_background_persistence_and_broadcast() {
    let protocol = fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp").unwrap();
    let store = fs::read_to_string("firmware/esp32s3_controller/main/gamepad_store.cpp").unwrap();
    assert!(protocol.contains("pm_gamepad_mapping_mutate"));
    assert!(protocol.contains("mapping_apply_callback"));
    assert!(protocol.contains("gamepad_store_schedule"));
    assert!(protocol.contains("mapping_event_dirty = true"));
    assert!(store.contains("gamepad_store_stage"));
    assert!(store.contains("nvs_commit"));
}

#[test]
fn archive_v3_is_validated_and_carries_the_confirmed_mapping() {
    let protocol = fs::read_to_string("firmware/esp32s3_controller/main/state_protocol.cpp").unwrap();
    let rust = fs::read_to_string("src/device_state.rs").unwrap();
    let android = fs::read_to_string(
        "android/app/src/main/java/com/periphmanager/android/state/ControllerArchive.kt",
    ).unwrap();
    assert!(protocol.contains("gamepad_mapping_b64"));
    assert!(protocol.contains("cJSON_ParseWithLength"));
    assert!(protocol.contains("PM_GAMEPAD_MAPPING_MAX_ENCODED_SIZE"));
    assert!(rust.contains("DEVICE_ARCHIVE_VERSION_V3: u32 = 3"));
    assert!(rust.contains("gamepad_mapping_b64"));
    assert!(android.contains("const val CURRENT_VERSION = 3"));
    assert!(android.contains("gamepad_mapping_b64"));
}

#[test]
fn rust_archive_codec_migrates_v2_and_decodes_v3_mapping_bytes() {
    let v2 = br#"{"format_version":2,"created_at_utc":"now","context":"Primary","control_state":{},"apex_settings":null,"macro_vault":{"index_pvault":null,"pack_files":[]},"presets":{}}"#;
    let migrated = DeviceArchiveV2::decode(v2).unwrap();
    assert_eq!(migrated.format_version, 3);
    assert!(migrated.gamepad_mapping_b64.is_none());

    let v3 = br#"{"format_version":3,"created_at_utc":"now","context":"Primary","control_state":{},"apex_settings":null,"macro_vault":{"index_pvault":null,"pack_files":[]},"presets":{},"gamepad_mapping_b64":"AQIDBA=="}"#;
    let decoded = DeviceArchiveV2::decode(v3).unwrap();
    assert_eq!(decoded.gamepad_mapping_b64, Some(vec![1, 2, 3, 4]));
    let desktop = DeviceArchive::decode(v3).unwrap();
    assert_eq!(desktop.gamepad_mapping_b64, Some(vec![1, 2, 3, 4]));
}
