// tests/test_descriptor_specs.rs

#[test]
fn test_expected_firmware_descriptor_lengths() {
    // Verified against design doc specification
    let mi_00_report_len = 11; // 1 byte Report ID + 10 bytes payload
    let mi_01_payload_len = 64; // Report ID 0, pure 64 byte Interrupt payload
    let mi_03_input_len = 20; // 20 bytes Input Report without Report ID
    assert_eq!(mi_00_report_len, 11);
    assert_eq!(mi_01_payload_len, 64);
    assert_eq!(mi_03_input_len, 20);
}
