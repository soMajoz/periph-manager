// tests/test_no_touch_verification.rs
//! Certifies No-Touch safety gatekeeper for Logitech G502 HERO (VID 0x046D, PID 0xC08B).
//! Strictly isolates RP2040 bridge firmware matching the 12-character serial pattern "157832%04X4B"
//! while rejecting real physical hardware and malformed strings.

use periph_manager::buffer_norm::is_bridge_serial;

#[test]
fn certify_no_touch_physical_hardware() {
    // Real Logitech G502 HERO serial numbers from live hardware captures
    let physical_serials = vec![
        "157832713332",
        "157832000000",
        "157832999932",
        "0A123456789A", // Different prefix
    ];
    
    for s in physical_serials {
        assert!(!is_bridge_serial(Some(s)), "Security violation: Real hardware {} failed gate", s);
    }
    
    // Malformed serial numbers (wrong length, wrong prefix, missing 4B suffix)
    let malformed_serials = vec![
        "15783200004A", // Invalid suffix (not 4B)
        "15783100004B", // Invalid prefix (not 157832)
        "157832AA4E4",  // Too short (11 chars)
        "157832AA4E4B0", // Too long (13 chars)
        "1302200CAA3E5303284728A6AA9C1A4B", // Legacy Corsair 32-char pattern
    ];
    
    for s in malformed_serials {
        assert!(!is_bridge_serial(Some(s)), "Security violation: Malformed serial {} incorrectly accepted", s);
    }
    
    // Valid bridge serial strings matching our 12-character pattern
    let valid_bridges = vec![
        "157832AA4E4B",
        "15783200004B",
        "157832FFFF4B",
        "15783212344B",
    ];
    
    for s in valid_bridges {
        assert!(is_bridge_serial(Some(s)), "Bridge serial {} incorrectly rejected", s);
    }
}
