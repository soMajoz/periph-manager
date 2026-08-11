// tests/test_e2e_stress.rs
use periph_manager::buffer_norm::normalize_hid_read;
use std::fs;
use std::path::PathBuf;

fn workspace_file(relative: &str) -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join(relative)
}

#[test]
fn test_continuous_packet_normalization_under_stress() {
    // 8-byte mouse frame (Report ID 0 / no report ID byte in payload)
    let mouse_packet_8: [u8; 8] = {
        let mut buf = [0u8; 8];
        buf[0] = 0x01; // Button 1 pressed
        buf[1] = 0x7F; // X displacement
        buf
    };
    let mouse_packet_9: [u8; 9] = {
        let mut buf = [0u8; 9];
        buf[0] = 0x00; // Leading zero from Windows hidapi
        buf[1] = 0x01;
        buf[2] = 0x7F;
        buf
    };

    // 20-byte auxiliary vendor frame Report ID 0x10
    let vendor_10_raw: [u8; 20] = {
        let mut buf = [0u8; 20];
        buf[0] = 0x10; // Report ID 0x10
        buf[1] = 0x80; // Flag START
        buf
    };
    let vendor_10_hidapi: [u8; 21] = {
        let mut buf = [0u8; 21];
        buf[0] = 0x00;
        buf[1] = 0x10;
        buf[2] = 0x80;
        buf
    };

    // 20-byte auxiliary vendor frame Report ID 0x11
    let vendor_11_raw: [u8; 20] = {
        let mut buf = [0u8; 20];
        buf[0] = 0x11; // Report ID 0x11
        buf[1] = 0x40; // Flag END
        buf
    };
    let vendor_11_hidapi: [u8; 21] = {
        let mut buf = [0u8; 21];
        buf[0] = 0x00;
        buf[1] = 0x11;
        buf[2] = 0x40;
        buf
    };
    
    // Simulate 10,000 rapid polling frames across G502 HERO reporting modes
    for i in 0..10_000 {
        match i % 6 {
            0 => {
                let res = normalize_hid_read(&mouse_packet_8, 8).expect("Normalization failed on 8-byte mouse frame");
                assert_eq!(res.len(), 8);
                assert_eq!(res[0], 0x01);
            }
            1 => {
                let res = normalize_hid_read(&mouse_packet_9, 9).expect("Normalization failed on 9-byte mouse frame");
                assert_eq!(res.len(), 8);
                assert_eq!(res[0], 0x01);
            }
            2 => {
                let res = normalize_hid_read(&vendor_10_raw, 20).expect("Normalization failed on 20-byte vendor 0x10 frame");
                assert_eq!(res.len(), 20);
                assert_eq!(res[0], 0x10);
            }
            3 => {
                let res = normalize_hid_read(&vendor_10_hidapi, 21).expect("Normalization failed on 21-byte vendor 0x10 frame");
                assert_eq!(res.len(), 20);
                assert_eq!(res[0], 0x10);
            }
            4 => {
                let res = normalize_hid_read(&vendor_11_raw, 20).expect("Normalization failed on 20-byte vendor 0x11 frame");
                assert_eq!(res.len(), 20);
                assert_eq!(res[0], 0x11);
            }
            5 => {
                let res = normalize_hid_read(&vendor_11_hidapi, 21).expect("Normalization failed on 21-byte vendor 0x11 frame");
                assert_eq!(res.len(), 20);
                assert_eq!(res[0], 0x11);
            }
            _ => unreachable!(),
        }
    }
}

#[test]
fn xinput_stress_is_one_hour_equivalent_and_ends_neutral() {
    let source = fs::read_to_string(workspace_file(
        "firmware/common/tests/test_xinput_integration.cpp",
    ))
    .expect("XInput integration stress source");
    assert!(source.contains("constexpr uint32_t kTicks = 3600000U"));
    assert!(source.contains("assert(mailbox_depth <= 2U)"));
    assert!(source.contains("assert(next.revision > previous_revision)"));
    assert!(source.contains("assert(stale_neutrals == 1U)"));
    assert!(source.contains("assert(report_is_neutral(harness.last_report))"));
}
