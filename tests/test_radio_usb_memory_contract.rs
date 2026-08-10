#[test]
fn rejected_wifi_transport_cannot_consume_heap_before_usb_hid() {
    let main = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp")
        .expect("controller main should be readable");
    let cmake = std::fs::read_to_string("firmware/esp32s3_controller/main/CMakeLists.txt")
        .expect("controller CMake should be readable");

    assert!(
        !main.contains("wifi_transport_start("),
        "Wi-Fi initialization exhausts USBH endpoint/control-pipe heap on the Corsair/Bloody hub"
    );
    assert!(!cmake.contains("wifi_transport.cpp"));
    assert!(!cmake.contains("esp_wifi"));
}
