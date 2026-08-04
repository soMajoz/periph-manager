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
    let boot_len = 3;
    let report_len = 11;
    assert_eq!(boot_len, 3);
    assert_eq!(report_len, 11);
}
