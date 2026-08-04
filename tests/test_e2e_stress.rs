// tests/test_e2e_stress.rs
use periph_manager::buffer_norm::normalize_hid_read;

#[test]
fn test_continuous_packet_normalization_under_stress() {
    let raw_packet_65: [u8; 65] = {
        let mut buf = [0u8; 65];
        buf[0] = 0x00; // Leading zero Report ID from Windows hidapi
        buf[1] = 0x01; // Report ID 1
        buf[2] = 0x7F; // X displacement
        buf
    };
    
    let raw_packet_64: [u8; 64] = {
        let mut buf = [0u8; 64];
        buf[0] = 0x01;
        buf[1] = 0x7F;
        buf
    };
    
    // Simulate 10,000 rapid polling frames alternating between driver reporting modes
    for i in 0..10_000 {
        if i % 2 == 0 {
            let res = normalize_hid_read(&raw_packet_65, 65).expect("Normalization failed on 65");
            assert_eq!(res.len(), 64);
            assert_eq!(res[0], 0x01);
        } else {
            let res = normalize_hid_read(&raw_packet_64, 64).expect("Normalization failed on 64");
            assert_eq!(res.len(), 64);
            assert_eq!(res[0], 0x01);
        }
    }
}
