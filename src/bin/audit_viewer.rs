#![windows_subsystem = "windows"]

/// audit_viewer — Graphical Forensic Audit Report Viewer
/// Scrollable GUI window showing all findings with severity/category grouping.

#[path = "../sys_auditor.rs"]
mod sys_auditor;

use sys_auditor::{run_full_audit, AuditFinding, AuditReport, FindingSeverity};

use std::sync::{Arc, Mutex};
use std::thread;
use eframe::egui::{self, *};

fn main() -> Result<(), eframe::Error> {
    let options = eframe::NativeOptions {
        viewport: ViewportBuilder::default()
            .with_inner_size([1200.0, 800.0])
            .with_min_inner_size([900.0, 600.0])
            .with_title("PC Forensic Audit Viewer — TEST MODE (Read-Only)"),
        ..Default::default()
    };
    eframe::run_native("audit_viewer", options, Box::new(|cc| Ok(Box::new(App::new(cc)))))
}

// ─── SHARED STATE ─────────────────────────────────────────────────────────────

#[derive(Clone, PartialEq)]
enum Tab { All, Critical, Moderate, Info, Suppressed }

struct App {
    progress: Arc<Mutex<Vec<String>>>,
    report:   Arc<Mutex<Option<AuditReport>>>,
    cached:   Option<CachedReport>,  // cloned out of mutex for rendering

    search: String,
    tab:    Tab,
    expanded: std::collections::HashSet<usize>,
    collapsed_cats: std::collections::HashSet<String>,
}

/// A fully cloned snapshot of the report used for rendering (avoids borrow conflicts)
struct CachedReport {
    findings: Vec<AuditFinding>,
    total_real: usize,
    total_suppressed: usize,
    n_critical: usize,
    n_moderate: usize,
    n_info: usize,
}

impl CachedReport {
    fn from(r: &AuditReport) -> Self {
        let real = r.real_findings();
        Self {
            findings: r.findings.clone(),
            total_real: real.len(),
            total_suppressed: r.total_suppressed(),
            n_critical: real.iter().filter(|f| f.severity == FindingSeverity::Critical).count(),
            n_moderate: real.iter().filter(|f| f.severity == FindingSeverity::Moderate).count(),
            n_info:     real.iter().filter(|f| f.severity == FindingSeverity::Info).count(),
        }
    }
}

impl App {
    fn new(cc: &eframe::CreationContext) -> Self {
        apply_theme(&cc.egui_ctx);

        let progress: Arc<Mutex<Vec<String>>> = Arc::new(Mutex::new(Vec::new()));
        let report:   Arc<Mutex<Option<AuditReport>>> = Arc::new(Mutex::new(None));

        let p2 = progress.clone();
        let r2 = report.clone();
        thread::spawn(move || {
            let result = run_full_audit(&mut |msg| { p2.lock().unwrap().push(msg.to_string()); });
            *r2.lock().unwrap() = Some(result);
        });

        Self { progress, report, cached: None, search: String::new(),
               tab: Tab::All, expanded: Default::default(), collapsed_cats: Default::default() }
    }
}

fn apply_theme(ctx: &egui::Context) {
    let mut s = (*ctx.style()).clone();
    s.visuals.dark_mode = true;
    s.visuals.panel_fill     = Color32::from_rgb(11, 13, 18);
    s.visuals.window_fill    = Color32::from_rgb(11, 13, 18);
    s.visuals.faint_bg_color = Color32::from_rgb(18, 22, 32);
    s.visuals.widgets.noninteractive.bg_fill = Color32::from_rgb(16, 19, 28);
    s.visuals.widgets.inactive.bg_fill   = Color32::from_rgb(22, 27, 40);
    s.visuals.widgets.inactive.rounding  = Rounding::same(5.0);
    s.visuals.widgets.hovered.bg_fill    = Color32::from_rgb(35, 43, 62);
    s.visuals.widgets.hovered.bg_stroke  = Stroke::new(1.0, Color32::from_rgb(40, 200, 255));
    s.visuals.widgets.active.bg_fill     = Color32::from_rgb(55, 66, 92);
    ctx.set_style(s);
}

fn sev_color(s: &FindingSeverity) -> Color32 {
    match s {
        FindingSeverity::Critical => Color32::from_rgb(255, 70, 70),
        FindingSeverity::Moderate => Color32::from_rgb(255, 188, 36),
        FindingSeverity::Info     => Color32::from_rgb(72, 155, 255),
    }
}
fn sev_bg(s: &FindingSeverity) -> Color32 {
    match s {
        FindingSeverity::Critical => Color32::from_rgba_premultiplied(80, 18, 18, 220),
        FindingSeverity::Moderate => Color32::from_rgba_premultiplied(72, 52, 8, 220),
        FindingSeverity::Info     => Color32::from_rgba_premultiplied(12, 42, 82, 220),
    }
}
fn sev_icon(s: &FindingSeverity) -> &'static str {
    match s {
        FindingSeverity::Critical => "🔴 CRITICAL",
        FindingSeverity::Moderate => "🟡 MODERATE",
        FindingSeverity::Info     => "🔵  INFO   ",
    }
}
fn safe_trunc(s: &str, max: usize) -> String {
    if s.len() <= max { return s.to_string(); }
    let mut b = max;
    while !s.is_char_boundary(b) { b -= 1; }
    format!("{}…", &s[..b])
}

// ─── MAIN RENDER ─────────────────────────────────────────────────────────────

impl eframe::App for App {
    fn update(&mut self, ctx: &egui::Context, _: &mut eframe::Frame) {
        // Drain completed report into cache
        if self.cached.is_none() {
            let guard = self.report.lock().unwrap();
            if let Some(r) = guard.as_ref() {
                self.cached = Some(CachedReport::from(r));
            }
        }
        if self.cached.is_none() {
            ctx.request_repaint_after(std::time::Duration::from_millis(100));
        }

        // TOP BAR
        TopBottomPanel::top("top").min_height(50.0).show(ctx, |ui| {
            ui.add_space(8.0);
            ui.horizontal(|ui| {
                ui.add_space(14.0);
                ui.label(RichText::new("🔍  PC FORENSIC AUDIT VIEWER")
                    .size(19.0).strong().color(Color32::from_rgb(255, 64, 145)));
                ui.add_space(14.0);
                ui.label(RichText::new("TEST MODE — READ ONLY — ZERO MODIFICATIONS")
                    .size(11.0).color(Color32::from_rgb(60, 190, 255)));
            });
        });

        // BOTTOM STATUS BAR
        TopBottomPanel::bottom("bot").min_height(26.0).show(ctx, |ui| {
            ui.add_space(4.0);
            ui.horizontal(|ui| {
                ui.add_space(14.0);
                if let Some(c) = &self.cached {
                    ui.label(RichText::new(format!(
                        "✅ Scan complete  ·  {} confirmed  ·  🔴 {}  🟡 {}  🔵 {}  ·  ⚪ {} suppressed",
                        c.total_real, c.n_critical, c.n_moderate, c.n_info, c.total_suppressed))
                        .size(11.0).color(Color32::from_rgb(80, 215, 140)));
                } else {
                    let last = self.progress.lock().unwrap().last().cloned().unwrap_or_default();
                    ui.label(RichText::new(format!("⏳  {}", last))
                        .size(11.0).color(Color32::from_rgb(150, 175, 210)));
                }
            });
        });

        CentralPanel::default()
            .frame(egui::Frame::default()
                .fill(Color32::from_rgb(11, 13, 18))
                .inner_margin(Margin::same(0.0)))
            .show(ctx, |ui| {
                if self.cached.is_none() {
                    show_loading(ui, &self.progress);
                    return;
                }

                // ── TOOLBAR ──────────────────────────────────────────────────
                let (n_all, n_crit, n_mod, n_inf, n_sup) = {
                    let c = self.cached.as_ref().unwrap();
                    (c.total_real + c.total_suppressed, c.n_critical, c.n_moderate, c.n_info, c.total_suppressed)
                };

                Frame::default()
                    .fill(Color32::from_rgb(15, 18, 27))
                    .stroke(Stroke::new(1.0, Color32::from_rgb(32, 40, 58)))
                    .inner_margin(Margin::symmetric(12.0, 7.0))
                    .show(ui, |ui| {
                        ui.horizontal(|ui| {
                            let tab_data = [
                                ("ALL",        Tab::All,        n_all),
                                ("CRITICAL",   Tab::Critical,   n_crit),
                                ("MODERATE",   Tab::Moderate,   n_mod),
                                ("INFO",       Tab::Info,       n_inf),
                                ("SUPPRESSED", Tab::Suppressed, n_sup),
                            ];
                            for (label, tab, count) in tab_data {
                                let active = self.tab == tab;
                                let fg = if active { Color32::WHITE } else { Color32::from_rgb(145, 162, 195) };
                                let bg = if active { Color32::from_rgb(255, 64, 145) } else { Color32::from_rgb(22, 27, 42) };
                                let btn = Button::new(
                                    RichText::new(format!("{} ({})", label, count)).size(12.0).strong().color(fg)
                                ).fill(bg).rounding(Rounding::same(5.0));
                                if ui.add(btn).clicked() { self.tab = tab; }
                                ui.add_space(2.0);
                            }

                            ui.add_space(16.0);
                            ui.separator();
                            ui.add_space(10.0);
                            ui.label(RichText::new("🔎").size(14.0));
                            ui.add(TextEdit::singleline(&mut self.search)
                                .hint_text("Search by keyword, source, or detail…")
                                .desired_width(300.0)
                                .text_color(Color32::WHITE));
                            if !self.search.is_empty() && ui.small_button("✕").clicked() {
                                self.search.clear();
                            }
                        });
                    });

                // ── BUILD FILTERED VIEW ───────────────────────────────────────
                let q = self.search.to_lowercase();
                let findings_snap = self.cached.as_ref().unwrap().findings.clone();

                let visible: Vec<(usize, &AuditFinding)> = findings_snap.iter().enumerate()
                    .filter(|(_, f)| match &self.tab {
                        Tab::All        => !f.suppressed,
                        Tab::Critical   => !f.suppressed && f.severity == FindingSeverity::Critical,
                        Tab::Moderate   => !f.suppressed && f.severity == FindingSeverity::Moderate,
                        Tab::Info       => !f.suppressed && f.severity == FindingSeverity::Info,
                        Tab::Suppressed => f.suppressed,
                    })
                    .filter(|(_, f)| q.is_empty()
                        || f.category.to_lowercase().contains(&q)
                        || f.source.to_lowercase().contains(&q)
                        || f.detail.to_lowercase().contains(&q)
                        || f.matched_term.to_lowercase().contains(&q))
                    .collect();

                // Group by category (preserve order)
                let mut groups: Vec<(String, Vec<(usize, &AuditFinding)>)> = Vec::new();
                for (gi, f) in &visible {
                    if groups.last().map(|g: &(String, _)| &g.0) == Some(&f.category) {
                        groups.last_mut().unwrap().1.push((*gi, f));
                    } else {
                        groups.push((f.category.clone(), vec![(*gi, f)]));
                    }
                }

                // Visible count strip
                Frame::default()
                    .fill(Color32::from_rgb(12, 15, 22))
                    .inner_margin(Margin::symmetric(14.0, 3.0))
                    .show(ui, |ui| {
                        ui.horizontal(|ui| {
                            ui.label(RichText::new(format!("{} finding(s) shown", visible.len()))
                                .size(11.0).color(Color32::from_rgb(120, 145, 180)));
                            if !q.is_empty() {
                                ui.label(RichText::new(format!("  — filter: \"{}\"", q))
                                    .size(11.0).italics().color(Color32::from_rgb(255, 185, 55)));
                            }
                        });
                    });

                // ── SCROLLABLE FINDINGS ───────────────────────────────────────
                ScrollArea::vertical()
                    .auto_shrink([false; 2])
                    .show(ui, |ui| {
                        ui.add_space(6.0);

                        if groups.is_empty() {
                            ui.add_space(80.0);
                            ui.vertical_centered(|ui| {
                                ui.label(RichText::new("🔍  No findings match the current filter.")
                                    .size(15.0).color(Color32::from_rgb(90, 110, 150)));
                            });
                        }

                        for (cat_name, cat_findings) in &groups {
                            let collapsed = self.collapsed_cats.contains(cat_name);

                            // Category header
                            let hdr = Frame::default()
                                .fill(Color32::from_rgb(20, 25, 38))
                                .stroke(Stroke::new(1.0, Color32::from_rgb(38, 47, 70)))
                                .rounding(Rounding { nw: 8.0, ne: 8.0, sw: if collapsed { 8.0 } else { 0.0 }, se: if collapsed { 8.0 } else { 0.0 } })
                                .inner_margin(Margin::symmetric(14.0, 8.0))
                                .show(ui, |ui| {
                                    ui.set_width(ui.available_width() - 2.0);
                                    ui.horizontal(|ui| {
                                        ui.label(RichText::new(if collapsed { "▶" } else { "▼" })
                                            .color(Color32::from_rgb(255, 64, 145)).size(12.0));
                                        ui.add_space(6.0);
                                        ui.label(RichText::new(cat_name.to_uppercase())
                                            .size(13.0).strong().color(Color32::WHITE));
                                        ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                                            ui.label(RichText::new(format!("{} item(s)", cat_findings.len()))
                                                .size(11.0).color(Color32::from_rgb(130, 150, 185)));
                                        });
                                    });
                                });

                            if hdr.response.interact(Sense::click()).clicked() {
                                if collapsed { self.collapsed_cats.remove(cat_name); }
                                else { self.collapsed_cats.insert(cat_name.clone()); }
                            }

                            if collapsed { ui.add_space(4.0); continue; }

                            // Finding rows
                            for (row, (global_idx, f)) in cat_findings.iter().enumerate() {
                                let sev_col = if f.suppressed {
                                    Color32::from_rgb(70, 80, 105)
                                } else { sev_color(&f.severity) };

                                let bg = if row % 2 == 0 {
                                    Color32::from_rgb(14, 17, 24)
                                } else {
                                    Color32::from_rgb(17, 21, 31)
                                };
                                let is_exp = self.expanded.contains(global_idx);

                                Frame::default()
                                    .fill(bg)
                                    .stroke(Stroke::new(0.5, Color32::from_rgb(28, 34, 50)))
                                    .inner_margin(Margin { left: 0.0, right: 14.0, top: 0.0, bottom: 0.0 })
                                    .show(ui, |ui| {
                                        ui.set_width(ui.available_width() - 2.0);
                                        ui.horizontal_top(|ui| {
                                            // Severity stripe (left edge)
                                            let (rect, _) = ui.allocate_exact_size(
                                                Vec2::new(5.0, if is_exp { 90.0 } else { 62.0 }), Sense::hover());
                                            ui.painter().rect_filled(rect, Rounding::ZERO, sev_col);
                                            ui.add_space(10.0);

                                            ui.vertical(|ui| {
                                                ui.add_space(7.0);

                                                // Row 1: index + badge + keyword + score
                                                ui.horizontal(|ui| {
                                                    ui.label(RichText::new(format!("#{:<4}", global_idx + 1))
                                                        .size(10.5).monospace().color(Color32::from_rgb(75, 92, 125)));

                                                    if f.suppressed {
                                                        chip(ui, "⚪ SUPPRESSED", Color32::from_rgb(65, 75, 100),
                                                             Color32::from_rgb(65, 75, 100), Color32::from_rgb(130, 145, 175));
                                                        ui.add_space(4.0);
                                                        ui.label(RichText::new(format!("reason: {}", f.suppress_reason))
                                                            .size(10.0).italics().color(Color32::from_rgb(100, 115, 150)));
                                                    } else {
                                                        chip(ui, sev_icon(&f.severity), sev_bg(&f.severity), sev_col, sev_col);
                                                    }

                                                    ui.add_space(6.0);
                                                    // keyword chip
                                                    chip(ui,
                                                        &format!("\"{}\"", f.matched_term),
                                                        Color32::from_rgb(26, 32, 47),
                                                        Color32::from_rgb(58, 70, 100),
                                                        Color32::from_rgb(255, 218, 95));

                                                    ui.add_space(6.0);
                                                    // score chip
                                                    let (s_bg, s_bdr, s_fg) = if f.score >= 80 {
                                                        (Color32::from_rgb(15, 50, 30), Color32::from_rgb(45, 130, 80), Color32::from_rgb(80, 230, 140))
                                                    } else if f.score >= 50 {
                                                        (Color32::from_rgb(60, 45, 10), Color32::from_rgb(150, 110, 25), Color32::from_rgb(255, 195, 50))
                                                    } else {
                                                        (Color32::from_rgb(45, 25, 30), Color32::from_rgb(110, 60, 70), Color32::from_rgb(210, 120, 130))
                                                    };
                                                    chip(ui, &format!("🎯 SCORE {}", f.score), s_bg, s_bdr, s_fg);
                                                });

                                                ui.add_space(3.0);

                                                // Row 1.5: SCORE REASON
                                                if !f.score_reason.is_empty() {
                                                    ui.horizontal_wrapped(|ui| {
                                                        ui.label(RichText::new("SCR")
                                                            .size(10.0).strong().monospace()
                                                            .color(Color32::from_rgb(90, 165, 115)));
                                                        ui.add_space(4.0);
                                                        ui.label(RichText::new(&f.score_reason)
                                                            .size(11.0).color(Color32::from_rgb(135, 190, 155)));
                                                    });
                                                }

                                                ui.add_space(4.0);

                                                // Row 2: SOURCE
                                                ui.horizontal_wrapped(|ui| {
                                                    ui.label(RichText::new("SRC")
                                                        .size(10.0).strong().monospace()
                                                        .color(Color32::from_rgb(75, 100, 145)));
                                                    ui.add_space(4.0);
                                                    ui.label(RichText::new(&f.source)
                                                        .size(11.5).color(Color32::from_rgb(155, 180, 220)));
                                                });

                                                // Row 3: DETAIL (truncated unless expanded)
                                                let detail_shown = if is_exp {
                                                    f.detail.clone()
                                                } else {
                                                    safe_trunc(&f.detail, 180)
                                                };
                                                ui.horizontal_wrapped(|ui| {
                                                    ui.label(RichText::new("DTL")
                                                        .size(10.0).strong().monospace()
                                                        .color(Color32::from_rgb(75, 100, 145)));
                                                    ui.add_space(4.0);
                                                    ui.label(RichText::new(&detail_shown)
                                                        .size(11.0).color(Color32::from_rgb(198, 210, 232)));
                                                });

                                                // Expand/collapse toggle
                                                if f.detail.len() > 180 {
                                                    let lbl = if is_exp { "▲ collapse" } else { "▼ show full" };
                                                    if ui.add(Button::new(
                                                        RichText::new(lbl).size(10.0).color(Color32::from_rgb(70, 155, 255))
                                                    ).frame(false)).clicked() {
                                                        if is_exp { self.expanded.remove(global_idx); }
                                                        else { self.expanded.insert(*global_idx); }
                                                    }
                                                }

                                                ui.add_space(6.0);
                                            });
                                        });
                                    });
                            } // end findings loop

                            ui.add_space(6.0);
                        } // end groups loop

                        ui.add_space(24.0);
                    }); // end scroll area
            }); // end central panel
    }
}

// ─── HELPERS ─────────────────────────────────────────────────────────────────

fn show_loading(ui: &mut Ui, progress: &Arc<Mutex<Vec<String>>>) {
    ui.add_space(70.0);
    ui.vertical_centered(|ui| {
        ui.label(RichText::new("⚙️  Scanning system…")
            .size(22.0).color(Color32::from_rgb(255, 64, 145)));
        ui.add_space(18.0);
        Frame::default()
            .fill(Color32::from_rgb(16, 20, 30))
            .stroke(Stroke::new(1.0, Color32::from_rgb(38, 48, 70)))
            .rounding(Rounding::same(10.0))
            .inner_margin(Margin::same(18.0))
            .show(ui, |ui| {
                ui.set_width(600.0);
                let msgs = progress.lock().unwrap();
                for m in msgs.iter().rev().take(12) {
                    ui.label(RichText::new(m).size(12.5).color(Color32::from_rgb(130, 175, 220)));
                }
            });
    });
}

fn chip(ui: &mut Ui, label: &str, bg: Color32, border: Color32, text: Color32) {
    Frame::default()
        .fill(bg)
        .stroke(Stroke::new(1.0, border))
        .rounding(Rounding::same(4.0))
        .inner_margin(Margin::symmetric(5.0, 2.0))
        .show(ui, |ui| {
            ui.label(RichText::new(label).size(10.5).strong().color(text));
        });
}
