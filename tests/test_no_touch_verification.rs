// tests/test_no_touch_verification.rs
use periph_manager::buffer_norm::is_bridge_serial;

#[test]
fn certify_no_touch_physical_hardware() {
    // Verified real Corsair serials and common variations
    let physical_serials = vec![
        "0A123456789ABCDEF0123456789ABCDE",
        "1302200CAA3E00000000000000001A4A", // Invalid suffix
        "1302200CAA3D00000000000000001A4B", // Invalid prefix
        "1302200CAA3E0000000000000001A4B",  // 31 chars
        "1302200CAA3E000000000000000001A4B", // 33 chars
    ];
    
    for s in physical_serials {
        assert!(!is_bridge_serial(Some(s)), "Security violation: Real hardware {} failed gate", s);
    }
    
    let valid_bridge = "1302200CAA3E0123456789ABCDEF1A4B";
    assert!(is_bridge_serial(Some(valid_bridge)), "Bridge serial incorrectly rejected");
}
