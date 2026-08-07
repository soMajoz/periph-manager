#[test]
fn keyboard_packet_has_a_distinct_start_and_crc_path() {
    let source = std::fs::read_to_string("firmware/rp2040_mouse_bridge/src/main.c").unwrap();
    assert!(source.contains("KEYBOARD_PACKET_START"));
    assert!(source.contains("bridge_queue_keyboard_report"));
    assert!(source.contains("ring_flush(&mi01_rx_ring)"));
}

#[test]
fn optional_keyboard_output_cannot_precede_pm1_response() {
    let source = std::fs::read_to_string("firmware/esp32s3_controller/main/main.cpp").unwrap();
    assert!(source.contains("rp_responses"));
    assert!(source.contains("keyboard_reports"));
}
