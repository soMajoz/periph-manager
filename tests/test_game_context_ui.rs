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

#[test]
fn game_selector_lives_in_rust_navigation_instead_of_the_header() {
    let source = std::fs::read_to_string("src/main.rs")
        .expect("desktop source should be readable");
    assert!(source.contains("game_navigation_arrow"));
    assert!(source.contains("menu_button"));
    assert!(source.contains("render_context_change_modal"));
    assert!(!source.contains("game_navigation_dropdown"));
    assert!(!source.contains("from_id_source(\"active_game_dropdown\")"));
}

#[test]
fn game_selector_uses_a_vector_chevron_and_one_shared_outer_frame() {
    let source = std::fs::read_to_string("src/main.rs")
        .expect("desktop source should be readable");
    assert!(source.contains("line_segment"));
    assert!(source.contains("selector_rect"));
    assert!(source.contains("arrow_rect.min.x"));
    assert!(!source.contains("\"\\u{25BE}\""));
}
