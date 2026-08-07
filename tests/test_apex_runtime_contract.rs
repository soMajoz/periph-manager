#[test]
fn apex_runtime_has_no_random_or_rust_profile_dependency() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/apex_runtime.cpp")
        .unwrap_or_default();
    assert!(!source.contains("esp_random"));
    assert!(!source.contains("rand("));
    assert!(!source.contains("profile_runtime_"));
}

#[test]
fn apex_actions_are_edge_driven() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/apex_runtime.cpp")
        .expect("Apex runtime source should be readable");
    let header = std::fs::read_to_string("firmware/esp32s3_controller/main/apex_runtime.hpp")
        .expect("Apex runtime header should be readable");
    assert!(source.contains("void apex_runtime_tick()"));
    assert!(source.contains("PHASE_ARMOR"));
    assert!(header.contains("apex_runtime_tick"));
    let vectors = std::fs::read_to_string("firmware/esp32s3_controller/test/apex_runtime_vectors.json")
        .expect("Apex runtime vectors should be checked in");
    assert!(vectors.contains("caps_press_once"));
    assert!(vectors.contains("release_all"));
    assert!(vectors.contains("armor_requires_idle"));
}
