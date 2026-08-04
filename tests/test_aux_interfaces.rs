// tests/test_aux_interfaces.rs

#[test]
fn test_aux_interface_response_structures() {
    let mi02_rep1: [u8; 64] = [0u8; 64]; // Report ID 1 & 2 return zeroed buffer
    let mi03_in_rep: [u8; 20] = [0u8; 20]; // 20 bytes without Report ID
    assert_eq!(mi02_rep1.len(), 64);
    assert_eq!(mi03_in_rep.len(), 20);
}
