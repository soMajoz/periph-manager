// tests/test_buffer_normalization.rs
use periph_manager::buffer_norm::{is_target_rp2040_bridge, normalize_hid_read};

#[test]
fn test_normalize_hid_read_8_bytes_mouse() {
    let mut buf = [0u8; 9];
    buf[0] = 0x05;
    for i in 1..8 { buf[i] = i as u8 + 10; }
    let res = normalize_hid_read(&buf, 8).expect("Should parse 8-byte mouse frame");
    assert_eq!(res.len(), 8);
    assert_eq!(res[0], 0x05);
}

#[test]
fn test_normalize_hid_read_9_bytes_mouse_with_zero_leader() {
    let mut buf = [0u8; 9];
    buf[0] = 0x00; // Report ID 0 from hidapi
    buf[1] = 0x05;
    for i in 2..9 { buf[i] = (i - 1) as u8 + 10; }
    let res = normalize_hid_read(&buf, 9).expect("Should parse 9 bytes with leading 0x00");
    assert_eq!(res.len(), 8);
    assert_eq!(res[0], 0x05);
}

#[test]
fn test_normalize_hid_read_20_bytes_aux() {
    let mut buf = [0u8; 21];
    buf[0] = 0x10; // Vendor Report ID
    for i in 1..20 { buf[i] = i as u8; }
    let res = normalize_hid_read(&buf, 20).expect("Should parse 20-byte aux frame");
    assert_eq!(res.len(), 20);
    assert_eq!(res[0], 0x10);
}

#[test]
fn test_normalize_hid_read_21_bytes_aux_with_zero_leader() {
    let mut buf = [0u8; 21];
    buf[0] = 0x00; // Report ID 0 from hidapi
    buf[1] = 0x10;
    for i in 2..21 { buf[i] = (i - 1) as u8; }
    let res = normalize_hid_read(&buf, 21).expect("Should parse 21-byte aux frame with leading 0x00");
    assert_eq!(res.len(), 20);
    assert_eq!(res[0], 0x10);
}

#[test]
fn test_normalize_hid_read_64_bytes() {
    let mut buf = [0u8; 65];
    for i in 0..64 { buf[i] = i as u8 + 1; }
    let res = normalize_hid_read(&buf, 64).expect("Should parse 64 bytes");
    assert_eq!(res.len(), 64);
    assert_eq!(res[0], 1);
}

#[test]
fn test_normalize_hid_read_65_bytes_with_zero() {
    let mut buf = [0u8; 65];
    buf[0] = 0x00; // Report ID 0
    for i in 1..65 { buf[i] = i as u8; }
    let res = normalize_hid_read(&buf, 65).expect("Should parse 65 bytes with leading 0x00");
    assert_eq!(res.len(), 64);
    assert_eq!(res[0], 1);
}

#[test]
fn test_normalize_hid_read_invalid_size() {
    let buf = [0u8; 65];
    assert!(normalize_hid_read(&buf, 32).is_err());
    assert!(normalize_hid_read(&buf, 66).is_err());
    assert!(normalize_hid_read(&buf, 7).is_err());
}

#[test]
fn test_normalize_hid_read_rejects_short_storage_without_panicking() {
    assert!(normalize_hid_read(&[0u8; 7], 8).is_err());
    assert!(normalize_hid_read(&[0u8; 8], 9).is_err());
    assert!(normalize_hid_read(&[0u8; 19], 20).is_err());
    assert!(normalize_hid_read(&[0u8; 20], 21).is_err());
    assert!(normalize_hid_read(&[0u8; 63], 64).is_err());
    assert!(normalize_hid_read(&[0u8; 64], 65).is_err());
}

#[test]
fn test_no_touch_serial_selector() {
    // Genuine physical Logitech G502 HERO mouse serial numbers (should be IGNORED)
    assert_eq!(is_target_rp2040_bridge(Some("157832713332")), false);
    assert_eq!(is_target_rp2040_bridge(Some("157832000000")), false);
    assert_eq!(is_target_rp2040_bridge(Some("157832999932")), false);
    // The generated serial is normally 12 characters, but the host must not
    // whitelist its prefix or the board-specific middle digits.
    assert_eq!(is_target_rp2040_bridge(Some("157832AA4E4B")), true);
    assert_eq!(is_target_rp2040_bridge(Some("15783200004B")), true);
    // No marker, wrong length, or legacy serial remains rejected.
    assert_eq!(is_target_rp2040_bridge(Some("4B")), false);
    assert_eq!(is_target_rp2040_bridge(Some("1302200CAA9C1A4B")), false);
    assert_eq!(is_target_rp2040_bridge(None), false);
}
