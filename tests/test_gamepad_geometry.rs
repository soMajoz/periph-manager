use std::collections::BTreeSet;
use std::path::PathBuf;

use egui::{pos2, vec2, Rect};
use periph_manager::gamepad_geometry::{GamepadGeometry, GamepadShape};

const EXPECTED_TARGETS: [u8; 26] = [
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26,
];
const EXPECTED_FOCUS_ORDER: [u8; 26] = [
    7, 8, 5, 6, 12, 15, 14, 13, 18, 19, 20, 21, 16, 17, 9, 10, 11, 3, 4, 2, 1, 22, 23, 24, 25, 26,
];
const EXPECTED_LAYERS: [&str; 17] = [
    "active/a.png",
    "active/b.png",
    "active/back.png",
    "active/dpad_down.png",
    "active/dpad_left.png",
    "active/dpad_right.png",
    "active/dpad_up.png",
    "active/guide.png",
    "active/lb.png",
    "active/ls_click.png",
    "active/lt.png",
    "active/rb.png",
    "active/rs_click.png",
    "active/rt.png",
    "active/start.png",
    "active/x.png",
    "active/y.png",
];

fn asset_root() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("assets/gamepad/xbox360")
}

#[test]
fn embedded_geometry_has_the_complete_canonical_target_set_and_assets() {
    let geometry = GamepadGeometry::load_embedded().expect("embedded Xbox geometry");
    assert_eq!(geometry.version, 1);
    assert_eq!((geometry.art_width, geometry.art_height), (1545, 955));
    assert_eq!(geometry.focus_order, EXPECTED_FOCUS_ORDER);

    let targets = geometry
        .controls
        .iter()
        .map(|control| control.target)
        .collect::<BTreeSet<_>>();
    assert_eq!(targets, BTreeSet::from(EXPECTED_TARGETS));
    assert_eq!(geometry.controls.len(), EXPECTED_TARGETS.len());
    let layers = geometry
        .controls
        .iter()
        .map(|control| control.layer.as_str())
        .collect::<BTreeSet<_>>();
    assert_eq!(layers, BTreeSet::from(EXPECTED_LAYERS));

    let root = asset_root();
    assert!(root.join("controller_base_black.png").is_file());
    for control in &geometry.controls {
        assert!(control.x >= 0.0 && control.y >= 0.0);
        assert!(control.w > 0.0 && control.h > 0.0);
        assert!(control.x + control.w <= 1.0);
        assert!(control.y + control.h <= 1.0);
        assert!(
            root.join(&control.layer).is_file(),
            "missing {}",
            control.layer
        );
    }
}

#[test]
fn fit_preserves_art_aspect_ratio_and_usable_hit_targets() {
    let geometry = GamepadGeometry::load_embedded().unwrap();
    let viewport = Rect::from_min_size(pos2(15.0, 20.0), vec2(360.0, 640.0));
    let fitted = geometry.fit_into(viewport);

    assert!((fitted.art_rect.width() / fitted.art_rect.height() - 1545.0 / 955.0).abs() < 0.001);
    assert!(viewport.contains_rect(fitted.art_rect));
    assert_eq!(fitted.controls.len(), 26);
    for control in &fitted.controls {
        assert!(
            control.hit_rect.width() >= 32.0,
            "target {} width",
            control.target
        );
        assert!(
            control.hit_rect.height() >= 32.0,
            "target {} height",
            control.target
        );
        assert!(fitted.art_rect.contains_rect(control.hit_rect));
    }
}

#[test]
fn hit_testing_honors_shapes_and_exposes_stick_subcontrols() {
    let geometry = GamepadGeometry::load_embedded().unwrap();
    let a = geometry.control(1).unwrap();
    assert_eq!(a.shape, GamepadShape::Ellipse);
    assert_eq!(
        geometry.hit_test(pos2(a.x + a.w * 0.5, a.y + a.h * 0.5)),
        Some(1)
    );
    assert_eq!(geometry.hit_test(pos2(a.x, a.y)), None);

    let right_stick = geometry.control(17).unwrap();
    assert_eq!(
        geometry.hit_test(pos2(
            right_stick.x + right_stick.w * 0.5,
            right_stick.y + right_stick.h * 0.5,
        )),
        Some(17),
    );
    assert_eq!(GamepadGeometry::stick_subcontrols(16), [18, 19, 20, 21, 16]);
    assert_eq!(
        GamepadGeometry::stick_subcontrols(17),
        [22, 23, 24, 25, 17, 26]
    );
}

#[test]
fn embedded_png_decoder_accepts_the_vendored_base_and_layers() {
    let base = GamepadGeometry::decode_png(GamepadGeometry::embedded_base_png()).unwrap();
    assert_eq!((base.size[0], base.size[1]), (1545, 955));

    for layer in ["active/a.png", "active/lt.png", "active/rs_click.png"] {
        let decoded = GamepadGeometry::decode_png(
            GamepadGeometry::embedded_layer_png(layer).expect("known embedded layer"),
        )
        .unwrap();
        assert!(decoded.size[0] > 0 && decoded.size[1] > 0);
    }
    assert!(GamepadGeometry::embedded_layer_png("../outside.png").is_none());
}

#[test]
fn parser_rejects_duplicate_missing_out_of_bounds_and_unknown_geometry() {
    let original: serde_json::Value =
        serde_json::from_str(include_str!("../assets/gamepad/xbox360/geometry.json")).unwrap();

    let mut duplicate = original.clone();
    let first = duplicate["controls"][0].clone();
    duplicate["controls"].as_array_mut().unwrap().push(first);
    assert!(GamepadGeometry::from_json(&duplicate.to_string(), |_| true).is_err());

    let mut bad_target = original.clone();
    bad_target["controls"][25]["target"] = 27.into();
    assert!(GamepadGeometry::from_json(&bad_target.to_string(), |_| true).is_err());

    let mut out_of_bounds = original.clone();
    out_of_bounds["controls"][0]["x"] = 1.0.into();
    assert!(GamepadGeometry::from_json(&out_of_bounds.to_string(), |_| true).is_err());

    assert!(
        GamepadGeometry::from_json(&original.to_string(), |layer| { layer != "active/a.png" })
            .is_err()
    );
}
