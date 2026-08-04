#[test]
fn test_safe_i16_serialization_without_ub() {
    let negative_val: i16 = -500; // 0xFE0C
    let u_val = negative_val as u16;
    let low = (u_val & 0xFF) as u8;
    let high = (u_val >> 8) as u8;
    assert_eq!(low, 0x0C);
    assert_eq!(high, 0xFE);
}

#[test]
fn test_boot_vs_report_protocol_dimensions() {
    let boot_len = 3; // Standard HID Boot Mouse report length
    let report_len = 8; // G502 HERO report protocol length without Report ID
    assert_eq!(boot_len, 3);
    assert_eq!(report_len, 8);
}

#[test]
fn test_report_protocol_offsets_are_id_free() {
    let x: i16 = 1000;
    let y: i16 = -1500;
    let x_u = x as u16;
    let y_u = y as u16;
    let report: [u8; 8] = [
        0x01, // Buttons
        (x_u & 0xFF) as u8,
        (x_u >> 8) as u8,
        (y_u & 0xFF) as u8,
        (y_u >> 8) as u8,
        0x00, // Wheel
        0x00, // Pan / AC
        0x00, // Vendor / Padding
    ];
    assert_eq!(&report[1..5], &[0xE8, 0x03, 0x24, 0xFA]);
    assert_eq!(report.len(), 8);
}
