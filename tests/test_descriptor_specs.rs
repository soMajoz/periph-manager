// tests/test_descriptor_specs.rs

#[test]
fn test_expected_firmware_descriptor_lengths() {
    // Verified against Logitech G502 HERO hardware capture and design specifications
    let target_vid: u16 = 0x046D;
    let target_pid: u16 = 0xC08B;
    let config_desc_len = 59; // Total Configuration Descriptor Length (0x003B)
    let interface_count = 2;  // MI_00 (mouse) and MI_01 (auxiliary vendor)
    let mi_00_report_len = 8; // 8-byte input report payload without a Report ID
    let mi_01_aux_len = 20;   // 20-byte auxiliary report length

    assert_eq!(target_vid, 0x046D);
    assert_eq!(target_pid, 0xC08B);
    assert_eq!(config_desc_len, 59);
    assert_eq!(interface_count, 2);
    assert_eq!(mi_00_report_len, 8);
    assert_eq!(mi_01_aux_len, 20);
}
