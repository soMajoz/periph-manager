use std::collections::BTreeSet;

use egui::{pos2, vec2, ColorImage, Pos2, Rect};
use serde::Deserialize;

const GEOMETRY_JSON: &str = include_str!("../assets/gamepad/xbox360/geometry.json");
const EXPECTED_TARGETS: [u8; 26] = [
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26,
];

#[derive(Clone, Copy, Debug, Deserialize, Eq, PartialEq)]
#[serde(rename_all = "lowercase")]
pub enum GamepadShape {
    Rect,
    Ellipse,
}

#[derive(Clone, Debug, Deserialize, PartialEq)]
pub struct GamepadControl {
    pub target: u8,
    pub shape: GamepadShape,
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
    pub layer: String,
}

#[derive(Clone, Debug, Deserialize, PartialEq)]
pub struct GamepadGeometry {
    pub version: u8,
    pub art_width: u32,
    pub art_height: u32,
    pub focus_order: Vec<u8>,
    pub controls: Vec<GamepadControl>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct FittedGamepadControl {
    pub target: u8,
    pub shape: GamepadShape,
    pub visual_rect: Rect,
    pub hit_rect: Rect,
    pub layer: String,
}

#[derive(Clone, Debug, PartialEq)]
pub struct FittedGamepadGeometry {
    pub art_rect: Rect,
    pub controls: Vec<FittedGamepadControl>,
}

impl GamepadGeometry {
    pub fn load_embedded() -> Result<Self, String> {
        Self::from_json(GEOMETRY_JSON, |_| true)
    }

    pub fn from_json(json: &str, asset_exists: impl Fn(&str) -> bool) -> Result<Self, String> {
        let geometry: Self = serde_json::from_str(json).map_err(|error| error.to_string())?;
        geometry.validate(asset_exists)?;
        Ok(geometry)
    }

    pub fn control(&self, target: u8) -> Option<&GamepadControl> {
        self.controls
            .iter()
            .find(|control| control.target == target)
    }

    pub fn hit_test(&self, normalized_pos: Pos2) -> Option<u8> {
        self.controls
            .iter()
            .filter(|control| control.target <= 17)
            .find(|control| control.contains(normalized_pos))
            .map(|control| control.target)
    }

    pub fn stick_subcontrols(target: u8) -> &'static [u8] {
        match target {
            16 => &[18, 19, 20, 21, 16],
            17 => &[22, 23, 24, 25, 17, 26],
            _ => &[],
        }
    }

    pub fn fit_into(&self, viewport: Rect) -> FittedGamepadGeometry {
        assert!(viewport.width() > 0.0 && viewport.height() > 0.0);
        let art_aspect = self.art_width as f32 / self.art_height as f32;
        let viewport_aspect = viewport.width() / viewport.height();
        let art_size = if viewport_aspect > art_aspect {
            vec2(viewport.height() * art_aspect, viewport.height())
        } else {
            vec2(viewport.width(), viewport.width() / art_aspect)
        };
        let art_rect = Rect::from_center_size(viewport.center(), art_size);
        let controls = self
            .controls
            .iter()
            .map(|control| {
                let visual_rect = Rect::from_min_size(
                    pos2(
                        art_rect.left() + control.x * art_rect.width(),
                        art_rect.top() + control.y * art_rect.height(),
                    ),
                    vec2(control.w * art_rect.width(), control.h * art_rect.height()),
                );
                FittedGamepadControl {
                    target: control.target,
                    shape: control.shape,
                    visual_rect,
                    hit_rect: minimum_hit_rect(visual_rect, art_rect, 32.0),
                    layer: control.layer.clone(),
                }
            })
            .collect();
        FittedGamepadGeometry { art_rect, controls }
    }

    pub fn embedded_base_png() -> &'static [u8] {
        include_bytes!("../assets/gamepad/xbox360/controller_base_black.png")
    }

    pub fn embedded_layer_png(layer: &str) -> Option<&'static [u8]> {
        Some(match layer {
            "active/a.png" => include_bytes!("../assets/gamepad/xbox360/active/a.png"),
            "active/b.png" => include_bytes!("../assets/gamepad/xbox360/active/b.png"),
            "active/x.png" => include_bytes!("../assets/gamepad/xbox360/active/x.png"),
            "active/y.png" => include_bytes!("../assets/gamepad/xbox360/active/y.png"),
            "active/back.png" => include_bytes!("../assets/gamepad/xbox360/active/back.png"),
            "active/start.png" => include_bytes!("../assets/gamepad/xbox360/active/start.png"),
            "active/guide.png" => include_bytes!("../assets/gamepad/xbox360/active/guide.png"),
            "active/dpad_up.png" => include_bytes!("../assets/gamepad/xbox360/active/dpad_up.png"),
            "active/dpad_down.png" => {
                include_bytes!("../assets/gamepad/xbox360/active/dpad_down.png")
            }
            "active/dpad_left.png" => {
                include_bytes!("../assets/gamepad/xbox360/active/dpad_left.png")
            }
            "active/dpad_right.png" => {
                include_bytes!("../assets/gamepad/xbox360/active/dpad_right.png")
            }
            "active/lb.png" => include_bytes!("../assets/gamepad/xbox360/active/lb.png"),
            "active/rb.png" => include_bytes!("../assets/gamepad/xbox360/active/rb.png"),
            "active/lt.png" => include_bytes!("../assets/gamepad/xbox360/active/lt.png"),
            "active/rt.png" => include_bytes!("../assets/gamepad/xbox360/active/rt.png"),
            "active/ls_click.png" => {
                include_bytes!("../assets/gamepad/xbox360/active/ls_click.png")
            }
            "active/rs_click.png" => {
                include_bytes!("../assets/gamepad/xbox360/active/rs_click.png")
            }
            _ => return None,
        })
    }

    pub fn decode_png(bytes: &[u8]) -> Result<ColorImage, String> {
        let image = image::load_from_memory_with_format(bytes, image::ImageFormat::Png)
            .map_err(|error| error.to_string())?
            .to_rgba8();
        let size = [image.width() as usize, image.height() as usize];
        Ok(ColorImage::from_rgba_unmultiplied(size, image.as_raw()))
    }

    fn validate(&self, asset_exists: impl Fn(&str) -> bool) -> Result<(), String> {
        if self.version != 1 || self.art_width != 1545 || self.art_height != 955 {
            return Err("unsupported Xbox geometry header".to_owned());
        }
        if self.controls.len() != EXPECTED_TARGETS.len()
            || self.focus_order.len() != EXPECTED_TARGETS.len()
        {
            return Err("geometry must contain exactly 26 controls".to_owned());
        }
        if !asset_exists("controller_base_black.png") {
            return Err("controller base image is missing".to_owned());
        }
        let expected = BTreeSet::from(EXPECTED_TARGETS);
        let targets = self
            .controls
            .iter()
            .map(|control| control.target)
            .collect::<BTreeSet<_>>();
        let focus = self.focus_order.iter().copied().collect::<BTreeSet<_>>();
        if targets != expected || focus != expected {
            return Err("geometry target or focus set is not canonical".to_owned());
        }
        if self.focus_order.len() != focus.len() {
            return Err("geometry focus order contains duplicates".to_owned());
        }
        for control in &self.controls {
            let finite = [control.x, control.y, control.w, control.h]
                .iter()
                .all(|value| value.is_finite());
            if !finite
                || control.x < 0.0
                || control.y < 0.0
                || control.w <= 0.0
                || control.h <= 0.0
                || control.x + control.w > 1.0
                || control.y + control.h > 1.0
            {
                return Err(format!(
                    "target {} is outside normalized bounds",
                    control.target
                ));
            }
            if !control.layer.starts_with("active/")
                || control.layer.contains("..")
                || !control.layer.ends_with(".png")
                || !asset_exists(&control.layer)
                || Self::embedded_layer_png(&control.layer).is_none()
            {
                return Err(format!("target {} has an invalid layer", control.target));
            }
        }
        Ok(())
    }
}

fn minimum_hit_rect(rect: Rect, bounds: Rect, minimum: f32) -> Rect {
    let width = rect.width().max(minimum).min(bounds.width());
    let height = rect.height().max(minimum).min(bounds.height());
    let left = (rect.center().x - width * 0.5).clamp(bounds.left(), bounds.right() - width);
    let top = (rect.center().y - height * 0.5).clamp(bounds.top(), bounds.bottom() - height);
    Rect::from_min_size(pos2(left, top), vec2(width, height))
}

impl GamepadControl {
    fn contains(&self, point: Pos2) -> bool {
        if point.x < self.x
            || point.y < self.y
            || point.x > self.x + self.w
            || point.y > self.y + self.h
        {
            return false;
        }
        match self.shape {
            GamepadShape::Rect => true,
            GamepadShape::Ellipse => {
                let dx = (point.x - (self.x + self.w * 0.5)) / (self.w * 0.5);
                let dy = (point.y - (self.y + self.h * 0.5)) / (self.h * 0.5);
                dx * dx + dy * dy < 1.0
            }
        }
    }
}
