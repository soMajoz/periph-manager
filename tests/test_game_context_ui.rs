use periph_manager::game_context::{navigation_labels, supported_games, GameId};

#[test]
fn game_menu_contains_only_the_two_supported_games() {
    assert_eq!(supported_games(), &[GameId::Rust, GameId::Apex]);
}

#[test]
fn control_page_label_is_rust_and_apex_is_not_a_navigation_page() {
    let labels = navigation_labels();
    assert!(labels.contains(&"RUST"));
    assert!(!labels.contains(&"APEX"));
}
