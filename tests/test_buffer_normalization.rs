// tests/test_buffer_normalization.rs
use periph_manager::buffer_norm::{normalize_hid_read, is_target_rp2040_bridge};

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
}

#[test]
fn test_no_touch_serial_selector() {
    // Genuine physical Corsair mouse serial number (should be IGNORED)
    assert_eq!(is_target_rp2040_bridge(Some("1302200CAA3E18E060C29BADF5001900")), false);
    // Valid 32-char RP2040 bridge serial number ending in 1A4B
    assert_eq!(is_target_rp2040_bridge(Some("1302200CAA3E5303284728A6AA9C1A4B")), true);
    // Short / malformed string
    assert_eq!(is_target_rp2040_bridge(Some("1302200CAA3E1A4B")), false);
    assert_eq!(is_target_rp2040_bridge(None), false);
}
