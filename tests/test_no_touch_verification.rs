// tests/test_no_touch_verification.rs
//! Certifies No-Touch safety gatekeeper for Logitech G502 HERO (VID 0x046D, PID 0xC08B).
//! Strictly isolates RP2040 bridge firmware by its generated `4B` suffix while
//! rejecting real physical hardware without that marker.  The unique middle
//! digits are never a whitelist.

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
    
    // Strings without the bridge marker or with a non-generated length remain
    // physical/non-target devices.
    let malformed_serials = vec![
        "15783200004A", // Invalid suffix (not 4B)
        "1578310000AA", // Arbitrary non-marker suffix
        "157832AA4E40", // No bridge marker
        "1302200CAA3E5303284728A6AA9C1A4B", // Wrong length
    ];
    
    for s in malformed_serials {
        assert!(!is_bridge_serial(Some(s)), "Security violation: Malformed serial {} incorrectly accepted", s);
    }
    
    // The generated prefix remains fixed on the device; the host does not
    // whitelist any board-specific middle value and checks only the suffix.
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
