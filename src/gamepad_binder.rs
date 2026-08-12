use std::collections::BTreeMap;

use egui::{
    pos2, vec2, Align, Align2, Area, Color32, Context, FontId, Frame, Id, Layout, Order, Rect,
    RichText, Sense, Stroke, TextureHandle, TextureOptions,
};

use crate::gamepad_geometry::GamepadGeometry;
use crate::gamepad_mapping::{
    source_label, target_label, GamepadMappingSnapshot, GamepadMutation, SourceId, TargetId,
};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum GamepadBinderAction {
    Refresh,
    BeginCapture { token: u32, target: TargetId },
    CancelCapture,
    Mutate(GamepadMutation),
    Close,
}

#[derive(Clone, Copy, Debug, Default, Eq, PartialEq)]
pub enum GamepadBinderMode {
    #[default]
    Gameplay,
    Inventory,
}

#[derive(Clone, Debug, PartialEq)]
pub struct GamepadBinderLayout {
    pub modal_rect: Rect,
    pub art_region: Rect,
    pub art_rect: Rect,
    pub panel_rect: Rect,
    pub target_hit_rects: BTreeMap<u8, Rect>,
    pub selected_layer: Option<String>,
    pub horizontal_scrollbar: bool,
    pub leader_line_count: usize,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct CaptureCandidate {
    source: SourceId,
    target: TargetId,
}

#[derive(Default)]
struct GamepadTextures {
    base: Option<TextureHandle>,
    layers: BTreeMap<String, TextureHandle>,
}

pub struct GamepadBinderState {
    open: bool,
    mode: GamepadBinderMode,
    selected: Option<TargetId>,
    confirmed: Option<GamepadMappingSnapshot>,
    fresh: bool,
    capture_token: Option<u32>,
    capture_target: Option<TargetId>,
    candidate: Option<CaptureCandidate>,
    pending_revision: Option<u32>,
    last_error: Option<String>,
    next_token: u32,
    map_all_order: Vec<u8>,
    map_all_index: Option<usize>,
    map_all_finished: bool,
    last_layout: Option<GamepadBinderLayout>,
    textures: GamepadTextures,
}

impl Default for GamepadBinderState {
    fn default() -> Self {
        Self {
            open: false,
            mode: GamepadBinderMode::Gameplay,
            selected: None,
            confirmed: None,
            fresh: false,
            capture_token: None,
            capture_target: None,
            candidate: None,
            pending_revision: None,
            last_error: None,
            next_token: 1,
            map_all_order: Vec::new(),
            map_all_index: None,
            map_all_finished: false,
            last_layout: None,
            textures: GamepadTextures::default(),
        }
    }
}

impl GamepadBinderState {
    pub fn open(&mut self, snapshot: Option<GamepadMappingSnapshot>) {
        self.open = true;
        self.selected = self.selected.or_else(|| TargetId::new(1).ok());
        self.candidate = None;
        self.capture_token = None;
        self.capture_target = None;
        self.pending_revision = None;
        self.last_error = None;
        if let Some(snapshot) = snapshot {
            self.confirmed = Some(snapshot);
            self.fresh = true;
        } else {
            self.confirmed = None;
            self.fresh = false;
        }
    }

    pub fn close(&mut self) -> GamepadBinderAction {
        self.open = false;
        self.capture_token = None;
        self.capture_target = None;
        self.candidate = None;
        self.map_all_index = None;
        self.map_all_finished = false;
        GamepadBinderAction::Close
    }

    pub fn is_open(&self) -> bool {
        self.open
    }

    pub fn select_target(&mut self, target: TargetId) {
        self.selected = Some(target);
        self.candidate = None;
        self.last_error = None;
    }

    pub fn set_mode(&mut self, mode: GamepadBinderMode) {
        if self.mode == mode || self.pending_revision.is_some() ||
            self.capture_token.is_some() {
            return;
        }
        self.mode = mode;
        self.candidate = None;
        self.last_error = None;
        if mode == GamepadBinderMode::Inventory &&
            self.selected.is_some_and(|target| target.get() > 17) {
            self.selected = TargetId::new(1).ok();
        }
    }

    pub fn mode(&self) -> GamepadBinderMode { self.mode }

    pub fn selected_target(&self) -> Option<TargetId> {
        self.selected
    }

    pub fn begin_capture(&mut self) -> Result<GamepadBinderAction, String> {
        if self.pending_revision.is_some() {
            return Err("Wait for the controller to confirm the current change.".to_owned());
        }
        if !self.fresh {
            return Err("Refresh the controller mapping before capture.".to_owned());
        }
        let target = self
            .selected
            .ok_or_else(|| "Select a controller control first.".to_owned())?;
        if target.get() == 26 {
            return Err(
                "Mouse X/Y is a continuous camera axis; use the dedicated camera assignment."
                    .to_owned(),
            );
        }
        let token = self.allocate_token();
        self.capture_token = Some(token);
        self.capture_target = Some(target);
        self.candidate = None;
        self.last_error = None;
        Ok(GamepadBinderAction::BeginCapture { token, target })
    }

    pub fn cancel_capture(&mut self) -> GamepadBinderAction {
        self.capture_token = None;
        self.capture_target = None;
        self.candidate = None;
        GamepadBinderAction::CancelCapture
    }

    pub fn capture_token(&self) -> Option<u32> {
        self.capture_token
    }

    pub fn accept_capture(&mut self, token: u32, source: SourceId, target: TargetId) -> bool {
        if self.capture_token != Some(token) || self.capture_target != Some(target) {
            return false;
        }
        self.capture_token = None;
        self.capture_target = None;
        if self.mode == GamepadBinderMode::Inventory &&
            !(0x0101..=0x0108).contains(&source.get()) {
            self.last_error = Some(
                "Tab layout accepts physical mouse buttons 1-8 only.".to_owned(),
            );
            return true;
        }
        self.candidate = Some(CaptureCandidate { source, target });
        self.last_error = None;
        true
    }

    pub fn candidate_is_duplicate(&self) -> bool {
        let Some(candidate) = self.candidate else {
            return false;
        };
        self.confirmed.as_ref().is_some_and(|snapshot| match self.mode {
            GamepadBinderMode::Gameplay => snapshot.entries.iter().any(|entry| {
                entry.target == candidate.target && entry.source == candidate.source
            }),
            GamepadBinderMode::Inventory => {
                let index = usize::from(candidate.source.get() - 0x0101);
                snapshot.inventory_mouse_targets[index] == candidate.target.get()
            }
        })
    }

    pub fn apply_candidate(&mut self) -> Result<GamepadBinderAction, String> {
        let candidate = self
            .candidate
            .ok_or_else(|| "No captured input is waiting for review.".to_owned())?;
        if self.candidate_is_duplicate() {
            return Err("This input is already assigned to the selected control.".to_owned());
        }
        let revision = self.begin_mutation()?;
        self.candidate = None;
        let mutation = match self.mode {
            GamepadBinderMode::Gameplay => GamepadMutation::add(
                revision, candidate.target, candidate.source),
            GamepadBinderMode::Inventory => GamepadMutation::set_inventory_mouse(
                revision, candidate.source, Some(candidate.target)),
        };
        Ok(GamepadBinderAction::Mutate(mutation))
    }

    pub fn cancel_candidate(&mut self) {
        self.candidate = None;
    }

    pub fn remove_source(&mut self, source: SourceId) -> Result<GamepadBinderAction, String> {
        let target = self
            .selected
            .ok_or_else(|| "Select a controller control first.".to_owned())?;
        let revision = self.begin_mutation()?;
        let mutation = match self.mode {
            GamepadBinderMode::Gameplay => GamepadMutation::remove(
                revision, target, source),
            GamepadBinderMode::Inventory => GamepadMutation::set_inventory_mouse(
                revision, source, None),
        };
        Ok(GamepadBinderAction::Mutate(mutation))
    }

    pub fn clear_selected(&mut self) -> Result<GamepadBinderAction, String> {
        let target = self
            .selected
            .ok_or_else(|| "Select a controller control first.".to_owned())?;
        let revision = self.begin_mutation()?;
        if self.mode == GamepadBinderMode::Inventory {
            return Err("Remove the assigned mouse buttons individually.".to_owned());
        }
        Ok(GamepadBinderAction::Mutate(GamepadMutation::clear_target(revision, target)))
    }

    pub fn reset_defaults(&mut self) -> Result<GamepadBinderAction, String> {
        let revision = self.begin_mutation()?;
        let mutation = match self.mode {
            GamepadBinderMode::Gameplay => GamepadMutation::reset_defaults(revision),
            GamepadBinderMode::Inventory => GamepadMutation::reset_inventory_mouse(revision),
        };
        Ok(GamepadBinderAction::Mutate(mutation))
    }

    pub fn use_mouse_look(&mut self) -> Result<Option<GamepadBinderAction>, String> {
        let target = TargetId::new(26)?;
        let source = SourceId::new(0x0301)?;
        if self.confirmed.as_ref().is_some_and(|snapshot| {
            let sources: Vec<_> = snapshot
                .entries
                .iter()
                .filter(|entry| entry.target == target)
                .collect();
            sources.len() == 1 && sources[0].source == source
        }) {
            return Ok(None);
        }
        let revision = self.begin_mutation()?;
        Ok(Some(GamepadBinderAction::Mutate(
            GamepadMutation::replace_target(revision, target, source),
        )))
    }

    pub fn adjust_mouse_sensitivity(
        &mut self,
        delta_q8_8: i32,
    ) -> Result<Option<GamepadBinderAction>, String> {
        let current = self
            .confirmed
            .as_ref()
            .ok_or_else(|| "Controller mapping is not synchronized.".to_owned())?
            .sensitivity_q8_8;
        let value = (i32::from(current) + delta_q8_8).clamp(16, 8192) as u16;
        if value == current {
            return Ok(None);
        }
        let revision = self.begin_mutation()?;
        Ok(Some(GamepadBinderAction::Mutate(
            GamepadMutation::set_sensitivity(revision, value),
        )))
    }

    pub fn confirmed(&self) -> Option<&GamepadMappingSnapshot> {
        self.confirmed.as_ref()
    }

    pub fn pending_revision(&self) -> Option<u32> {
        self.pending_revision
    }

    pub fn is_fresh(&self) -> bool {
        self.fresh
    }

    pub fn accept_confirmed(&mut self, snapshot: GamepadMappingSnapshot) -> bool {
        if self.confirmed.as_ref().is_some_and(|confirmed| {
            !revision_is_newer_or_equal(snapshot.revision, confirmed.revision)
        }) {
            return false;
        }
        if let Some(expected) = self.pending_revision {
            if snapshot.revision != expected {
                return false;
            }
            self.pending_revision = None;
            self.advance_map_all_after_confirmation();
        }
        self.confirmed = Some(snapshot);
        self.fresh = true;
        self.last_error = None;
        true
    }

    pub fn reject_pending(&mut self, error: impl Into<String>) {
        self.pending_revision = None;
        self.last_error = Some(error.into());
    }

    pub fn mark_timeout(&mut self, error: impl Into<String>) {
        self.last_error = Some(error.into());
    }

    pub fn last_error(&self) -> Option<&str> {
        self.last_error.as_deref()
    }

    pub fn mark_event_gap(&mut self) -> GamepadBinderAction {
        self.fresh = false;
        self.pending_revision = None;
        self.capture_token = None;
        self.capture_target = None;
        self.candidate = None;
        GamepadBinderAction::Refresh
    }

    pub fn replace_session(&mut self) {
        self.confirmed = None;
        self.fresh = false;
        self.pending_revision = None;
        self.capture_token = None;
        self.capture_target = None;
        self.candidate = None;
        self.last_error = None;
    }

    pub fn start_map_all(&mut self, geometry: &GamepadGeometry) {
        self.map_all_order = geometry
            .focus_order
            .iter()
            .copied()
            .filter(|target| *target != 26)
            .collect();
        self.map_all_index = (!self.map_all_order.is_empty()).then_some(0);
        self.map_all_finished = self.map_all_order.is_empty();
        if let Some(target) = self.map_all_target() {
            self.select_target(target);
        }
    }

    pub fn map_all_target(&self) -> Option<TargetId> {
        let index = self.map_all_index?;
        self.map_all_order
            .get(index)
            .and_then(|target| TargetId::new(*target).ok())
    }

    pub fn map_all_skip(&mut self) {
        let Some(index) = self.map_all_index else {
            return;
        };
        let next = index + 1;
        if next >= self.map_all_order.len() {
            self.map_all_index = None;
            self.map_all_finished = true;
        } else {
            self.map_all_index = Some(next);
            self.selected = TargetId::new(self.map_all_order[next]).ok();
        }
        self.candidate = None;
    }

    pub fn map_all_back(&mut self) {
        if let Some(index) = self.map_all_index {
            let previous = index.saturating_sub(1);
            self.map_all_index = Some(previous);
            self.selected = TargetId::new(self.map_all_order[previous]).ok();
        } else if self.map_all_finished && !self.map_all_order.is_empty() {
            let last = self.map_all_order.len() - 1;
            self.map_all_index = Some(last);
            self.map_all_finished = false;
            self.selected = TargetId::new(self.map_all_order[last]).ok();
        }
        self.candidate = None;
    }

    pub fn map_all_finished(&self) -> bool {
        self.map_all_finished
    }

    pub fn cancel_map_all(&mut self) {
        self.map_all_index = None;
        self.map_all_finished = false;
        self.map_all_order.clear();
        self.candidate = None;
    }

    pub fn last_layout(&self) -> Option<&GamepadBinderLayout> {
        self.last_layout.as_ref()
    }

    fn allocate_token(&mut self) -> u32 {
        let token = self.next_token.max(1);
        self.next_token = token.wrapping_add(1).max(1);
        token
    }

    fn begin_mutation(&mut self) -> Result<u32, String> {
        if !self.fresh {
            return Err("Refresh the controller mapping before changing it.".to_owned());
        }
        if self.pending_revision.is_some() {
            return Err("A controller mapping change is already pending.".to_owned());
        }
        let revision = self
            .confirmed
            .as_ref()
            .ok_or_else(|| "Controller mapping is not synchronized.".to_owned())?
            .revision;
        let next = revision
            .checked_add(1)
            .ok_or_else(|| "Controller mapping revision overflow.".to_owned())?;
        self.pending_revision = Some(next);
        self.last_error = None;
        Ok(revision)
    }

    fn advance_map_all_after_confirmation(&mut self) {
        if self.map_all_index.is_some() {
            self.map_all_skip();
        }
    }

    fn sources_for_selected(&self) -> Vec<SourceId> {
        let Some(selected) = self.selected else {
            return Vec::new();
        };
        self.confirmed.as_ref().map(|snapshot| match self.mode {
            GamepadBinderMode::Gameplay => snapshot.entries.iter()
                .filter(|entry| entry.target == selected)
                .map(|entry| entry.source).collect(),
            GamepadBinderMode::Inventory => snapshot.inventory_mouse_targets.iter()
                .enumerate()
                .filter(|(_, target)| **target == selected.get())
                .filter_map(|(index, _)| SourceId::new(0x0101 + index as u16).ok())
                .collect(),
        }).unwrap_or_default()
    }

    fn ensure_textures(&mut self, context: &Context, geometry: &GamepadGeometry) {
        if self.textures.base.is_none() {
            if let Ok(image) = GamepadGeometry::decode_png(GamepadGeometry::embedded_base_png()) {
                self.textures.base = Some(context.load_texture(
                    "xbox360-controller-base",
                    image,
                    TextureOptions::LINEAR,
                ));
            }
        }
        let Some(selected) = self.selected else {
            return;
        };
        let Some(control) = geometry.control(selected.get()) else {
            return;
        };
        if self.textures.layers.contains_key(&control.layer) {
            return;
        }
        let Some(bytes) = GamepadGeometry::embedded_layer_png(&control.layer) else {
            return;
        };
        if let Ok(image) = GamepadGeometry::decode_png(bytes) {
            let texture = context.load_texture(
                format!("xbox360-{}", control.layer),
                image,
                TextureOptions::LINEAR,
            );
            self.textures.layers.insert(control.layer.clone(), texture);
        }
    }
}

pub fn render_gamepad_binder(
    context: &Context,
    state: &mut GamepadBinderState,
    geometry: &GamepadGeometry,
) -> Vec<GamepadBinderAction> {
    if !state.open {
        return Vec::new();
    }
    state.ensure_textures(context, geometry);
    let modal_rect = context.screen_rect();
    let layout = calculate_layout(modal_rect, geometry);
    let mut layout = layout;
    layout.selected_layer = state
        .selected
        .and_then(|target| geometry.control(target.get()))
        .map(|control| control.layer.clone());
    state.last_layout = Some(layout.clone());
    let mut actions = Vec::new();

    Area::new(Id::new("gamepad-binder-modal"))
        .order(Order::Foreground)
        .fixed_pos(modal_rect.min)
        .show(context, |ui| {
            ui.set_min_size(modal_rect.size());
            let local = Rect::from_min_size(pos2(0.0, 0.0), modal_rect.size());
            ui.painter()
                .rect_filled(local, 0.0, Color32::from_rgb(8, 11, 17));

            let local_art = layout.art_rect.translate(-modal_rect.min.to_vec2());
            if let Some(base) = &state.textures.base {
                ui.painter().image(
                    base.id(),
                    local_art,
                    Rect::from_min_max(pos2(0.0, 0.0), pos2(1.0, 1.0)),
                    Color32::WHITE,
                );
            } else {
                ui.painter().rect_stroke(
                    local_art,
                    18.0,
                    Stroke::new(2.0, Color32::from_rgb(72, 89, 112)),
                );
            }

            paint_selected_layer(ui, state, geometry, &layout, modal_rect);
            render_target_interactions(ui, state, geometry, &layout, modal_rect);
            render_header(ui, state, &layout, modal_rect, &mut actions);
            render_panel(ui, state, geometry, &layout, modal_rect, &mut actions);
        });
    actions
}

fn calculate_layout(modal_rect: Rect, geometry: &GamepadGeometry) -> GamepadBinderLayout {
    let outer = 20.0;
    let header = 48.0;
    let gap = 14.0;
    let content = Rect::from_min_max(
        pos2(modal_rect.left() + outer, modal_rect.top() + outer + header),
        pos2(modal_rect.right() - outer, modal_rect.bottom() - outer),
    );
    let panel_width = (content.width() * 0.31).clamp(248.0, 310.0);
    let panel_rect = Rect::from_min_max(
        pos2(content.right() - panel_width, content.top()),
        content.right_bottom(),
    );
    let art_region = Rect::from_min_max(
        content.left_top(),
        pos2(panel_rect.left() - gap, content.bottom()),
    );
    let fitted = geometry.fit_into(art_region);
    let target_hit_rects = fitted
        .controls
        .iter()
        .map(|control| (control.target, control.hit_rect))
        .collect();
    let selected_layer = None;
    GamepadBinderLayout {
        modal_rect,
        art_region,
        art_rect: fitted.art_rect,
        panel_rect,
        target_hit_rects,
        selected_layer,
        horizontal_scrollbar: false,
        leader_line_count: 0,
    }
}

fn paint_selected_layer(
    ui: &egui::Ui,
    state: &GamepadBinderState,
    geometry: &GamepadGeometry,
    layout: &GamepadBinderLayout,
    modal_rect: Rect,
) {
    let Some(selected) = state.selected else {
        return;
    };
    let fitted = geometry.fit_into(layout.art_region);
    let Some(control) = fitted
        .controls
        .iter()
        .find(|control| control.target == selected.get())
    else {
        return;
    };
    let local = control.visual_rect.translate(-modal_rect.min.to_vec2());
    if let Some(texture) = state.textures.layers.get(&control.layer) {
        ui.painter().image(
            texture.id(),
            local,
            Rect::from_min_max(pos2(0.0, 0.0), pos2(1.0, 1.0)),
            Color32::WHITE,
        );
    }
    ui.painter().rect_stroke(
        local.expand(3.0),
        8.0,
        Stroke::new(2.0, Color32::from_rgb(87, 184, 255)),
    );
}

fn render_target_interactions(
    ui: &mut egui::Ui,
    state: &mut GamepadBinderState,
    geometry: &GamepadGeometry,
    layout: &GamepadBinderLayout,
    modal_rect: Rect,
) {
    for target in 1..=17 {
        let Some(rect) = layout.target_hit_rects.get(&target) else {
            continue;
        };
        let local = rect.translate(-modal_rect.min.to_vec2());
        let response = ui.interact(local, Id::new(("gamepad-target", target)), Sense::click());
        if response.clicked() {
            if let Ok(target) = TargetId::new(target) {
                state.select_target(target);
            }
        }
        if response.hovered() {
            ui.painter().rect_stroke(
                local,
                7.0,
                Stroke::new(1.5, Color32::from_rgb(96, 166, 220)),
            );
        }
    }

    let Some(selected) = state.selected else {
        return;
    };
    let children = GamepadGeometry::stick_subcontrols(selected.get());
    if !children.is_empty() {
        let label = format!(
            "{}: choose a direction in the panel",
            target_label(selected)
        );
        ui.painter().text(
            pos2(
                layout.art_region.center().x - modal_rect.left(),
                layout.art_region.bottom() - modal_rect.top() - 10.0,
            ),
            Align2::CENTER_BOTTOM,
            label,
            FontId::proportional(13.0),
            Color32::from_rgb(151, 171, 194),
        );
    }
    let _ = geometry;
}

fn render_header(
    ui: &mut egui::Ui,
    state: &mut GamepadBinderState,
    layout: &GamepadBinderLayout,
    modal_rect: Rect,
    actions: &mut Vec<GamepadBinderAction>,
) {
    let rect = Rect::from_min_max(
        pos2(
            layout.modal_rect.left() + 20.0,
            layout.modal_rect.top() + 12.0,
        ),
        pos2(
            layout.modal_rect.right() - 20.0,
            layout.art_region.top() - 6.0,
        ),
    )
    .translate(-modal_rect.min.to_vec2());
    ui.allocate_ui_at_rect(rect, |ui| {
        ui.with_layout(Layout::left_to_right(Align::Center), |ui| {
            ui.heading(RichText::new("XBOX 360 MAPPING").strong());
            ui.add_space(12.0);
            if ui.selectable_label(
                state.mode == GamepadBinderMode::Gameplay, "GAMEPLAY").clicked() {
                state.set_mode(GamepadBinderMode::Gameplay);
            }
            if ui.selectable_label(
                state.mode == GamepadBinderMode::Inventory, "TAB · INVENTORY").clicked() {
                state.set_mode(GamepadBinderMode::Inventory);
            }
            let status = if state.pending_revision.is_some() {
                "WAITING FOR CONTROLLER"
            } else if state.capture_token.is_some() {
                "PRESS A PHYSICAL INPUT"
            } else if state.fresh {
                "CONFIRMED"
            } else {
                "REFRESH REQUIRED"
            };
            ui.label(
                RichText::new(status)
                    .small()
                    .color(Color32::from_rgb(105, 190, 255)),
            );
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if ui.button("Close").clicked() {
                    actions.push(state.close());
                }
            });
        });
    });
}

fn render_panel(
    ui: &mut egui::Ui,
    state: &mut GamepadBinderState,
    geometry: &GamepadGeometry,
    layout: &GamepadBinderLayout,
    modal_rect: Rect,
    actions: &mut Vec<GamepadBinderAction>,
) {
    let rect = layout.panel_rect.translate(-modal_rect.min.to_vec2());
    ui.allocate_ui_at_rect(rect, |ui| {
        Frame::none()
            .fill(Color32::from_rgb(15, 20, 29))
            .stroke(Stroke::new(1.0, Color32::from_rgb(43, 56, 73)))
            .rounding(12.0)
            .inner_margin(14.0)
            .show(ui, |ui| {
                ui.set_min_size(rect.size() - vec2(28.0, 28.0));
                let Some(selected) = state.selected else {
                    ui.label("Select a controller control.");
                    return;
                };
                ui.heading(target_label(selected));
                ui.label(
                    RichText::new(if state.mode == GamepadBinderMode::Inventory {
                        "Mouse buttons used while Tab inventory is open"
                    } else {
                        "Controller-confirmed sources"
                    })
                        .small()
                        .color(Color32::from_rgb(137, 153, 174)),
                );
                ui.add_space(6.0);

                let sources = state.sources_for_selected();
                if sources.is_empty() {
                    ui.label(RichText::new("No input assigned").italics());
                }
                for source in sources {
                    ui.horizontal(|ui| {
                        ui.label(source_label(source));
                        if ui.small_button("Remove").clicked() {
                            push_result(actions, state.remove_source(source), state);
                        }
                    });
                }

                let children = if state.mode == GamepadBinderMode::Gameplay {
                    GamepadGeometry::stick_subcontrols(selected.get())
                } else { &[] };
                if !children.is_empty() {
                    ui.separator();
                    ui.label("Stick controls");
                    if matches!(selected.get(), 17 | 22..=26) {
                        let configured = state.confirmed.as_ref().is_some_and(|snapshot| {
                            let mut sources = snapshot
                                .entries
                                .iter()
                                .filter(|entry| entry.target.get() == 26);
                            sources
                                .next()
                                .is_some_and(|entry| entry.source.get() == 0x0301)
                                && sources.next().is_none()
                        });
                        let label = if configured {
                            "CAMERA · MOUSE X/Y  ✓"
                        } else {
                            "USE MOUSE X/Y FOR CAMERA"
                        };
                        if ui
                            .add_enabled(
                                state.fresh && state.pending_revision.is_none(),
                                egui::Button::new(label),
                            )
                            .clicked()
                        {
                            match state.use_mouse_look() {
                                Ok(Some(action)) => actions.push(action),
                                Ok(None) => {}
                                Err(error) => state.last_error = Some(error),
                            }
                        }
                        if let Some(snapshot) = state.confirmed.as_ref() {
                            ui.label(format!(
                                "Apex ALC 0/1/0 · native mouse sensitivity: {:.1}",
                                f32::from(snapshot.sensitivity_q8_8) / 256.0,
                            ));
                            ui.horizontal(|ui| {
                                for (label, delta) in [("SENS −", -128), ("SENS +", 128)] {
                                    if ui
                                        .add_enabled(
                                            state.fresh && state.pending_revision.is_none(),
                                            egui::Button::new(label),
                                        )
                                        .clicked()
                                    {
                                        let result = state.adjust_mouse_sensitivity(delta);
                                        match result {
                                            Ok(Some(action)) => actions.push(action),
                                            Ok(None) => {}
                                            Err(error) => state.last_error = Some(error),
                                        }
                                    }
                                }
                            });
                        }
                    }
                    ui.horizontal_wrapped(|ui| {
                        for child in children {
                            let target = TargetId::new(*child).unwrap();
                            if ui
                                .selectable_label(
                                    state.selected == Some(target),
                                    target_label(target),
                                )
                                .clicked()
                            {
                                state.select_target(target);
                            }
                        }
                    });
                }

                ui.separator();
                if let Some(candidate) = state.candidate {
                    ui.label(format!("Captured: {}", source_label(candidate.source)));
                    ui.label(if state.mode == GamepadBinderMode::Inventory {
                        "This mouse button will activate the selected Xbox control only in Tab mode."
                    } else {
                        "This input will be added; existing bindings stay assigned."
                    });
                    ui.horizontal(|ui| {
                        if ui.button("Apply").clicked() {
                            push_result(actions, state.apply_candidate(), state);
                        }
                        if ui.button("Discard").clicked() {
                            state.cancel_candidate();
                        }
                    });
                } else if state.capture_token.is_some() {
                    ui.label("Waiting for ESP32-S3 input...");
                    if ui.button("Cancel capture").clicked() {
                        actions.push(state.cancel_capture());
                    }
                } else if selected.get() == 26 {
                    ui.label("Mouse X/Y is assigned through the camera control above.");
                } else if ui
                    .add_enabled(
                        state.fresh && state.pending_revision.is_none(),
                        egui::Button::new(if state.mode == GamepadBinderMode::Inventory {
                            "Bind mouse button for Tab"
                        } else { "Bind physical input" }),
                    )
                    .clicked()
                {
                    push_result(actions, state.begin_capture(), state);
                }

                ui.horizontal(|ui| {
                    if ui
                        .add_enabled(
                            state.mode == GamepadBinderMode::Gameplay && state.fresh && state.pending_revision.is_none(),
                            egui::Button::new("Clear control"),
                        )
                        .clicked()
                    {
                        push_result(actions, state.clear_selected(), state);
                    }
                    if ui
                        .add_enabled(
                            state.fresh && state.pending_revision.is_none(),
                            egui::Button::new("Defaults"),
                        )
                        .clicked()
                    {
                        push_result(actions, state.reset_defaults(), state);
                    }
                });

                ui.separator();
                if state.map_all_index.is_some() || state.map_all_finished {
                    if state.map_all_finished {
                        ui.label("Map All complete.");
                    } else if let Some(target) = state.map_all_target() {
                        ui.label(format!("Map All: {}", target_label(target)));
                    }
                    ui.horizontal(|ui| {
                        if ui.button("Back").clicked() {
                            state.map_all_back();
                        }
                        if ui.button("Skip").clicked() {
                            state.map_all_skip();
                        }
                        if ui.button("Cancel").clicked() {
                            state.cancel_map_all();
                        }
                    });
                } else if ui.button("Map All").clicked() {
                    state.start_map_all(geometry);
                }

                if !state.fresh && ui.button("Refresh from controller").clicked() {
                    actions.push(GamepadBinderAction::Refresh);
                }
                if let Some(error) = state.last_error() {
                    ui.add_space(8.0);
                    ui.colored_label(Color32::from_rgb(255, 119, 119), error);
                }
            });
    });
}

fn push_result(
    actions: &mut Vec<GamepadBinderAction>,
    result: Result<GamepadBinderAction, String>,
    state: &mut GamepadBinderState,
) {
    match result {
        Ok(action) => actions.push(action),
        Err(error) => state.last_error = Some(error),
    }
}

fn revision_is_newer_or_equal(candidate: u32, current: u32) -> bool {
    let distance = candidate.wrapping_sub(current);
    distance == 0 || distance < 0x8000_0000
}
