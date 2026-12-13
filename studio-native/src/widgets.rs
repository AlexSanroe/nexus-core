//! Reusable native widgets and deterministic layout math.
//!
//! `icon_button` allocates separate rectangles for the vector icon and the
//! text label, which makes overlapping glyphs structurally impossible.

use crate::icons::{self, Icon};
use egui::{Color32, FontId, Margin, Pos2, Rect, Response, RichText, Rounding, Sense, Stroke, Ui, Vec2};

pub const TOOLBAR_HEIGHT: f32 = 46.0;
pub const MENUBAR_HEIGHT: f32 = 30.0;
pub const STATUS_HEIGHT: f32 = 24.0;
pub const TABBAR_HEIGHT: f32 = 34.0;
pub const BREADCRUMB_HEIGHT: f32 = 24.0;
pub const WORKBENCH_MIN: f32 = 96.0;
pub const WORKBENCH_DEFAULT: f32 = 220.0;
pub const CHROME_HEIGHT: f32 = 158.0;
pub const EDITOR_MIN_HEIGHT: f32 = 140.0;

/// Upper bound for the bottom workbench: lets the user drag smoothly from
/// compact to full inspection height while guaranteeing the editor always
/// retains at least `EDITOR_MIN_HEIGHT` px.
pub fn workbench_max_height(window_height: f32) -> f32 {
    let available = window_height - CHROME_HEIGHT - EDITOR_MIN_HEIGHT;
    available.max(WORKBENCH_MIN)
}

pub fn clamp_workbench_height(requested: f32, window_height: f32) -> f32 {
    let max = workbench_max_height(window_height);
    requested.clamp(WORKBENCH_MIN, max.max(WORKBENCH_MIN))
}

pub fn pretty_bytes(bytes: u64) -> String {
    if bytes >= 1024 * 1024 {
        format!("{:.2} MB", bytes as f64 / (1024.0 * 1024.0))
    } else if bytes >= 1024 {
        format!("{:.1} KB", bytes as f64 / 1024.0)
    } else {
        format!("{} B", bytes)
    }
}

pub fn pretty_ms(ms: u128) -> String {
    if ms == 0 {
        "0 ms".to_string()
    } else if ms < 1000 {
        format!("{} ms", ms)
    } else {
        format!("{:.2} s", ms as f64 / 1000.0)
    }
}

/// A button with a dedicated icon box and a dedicated text box.
pub fn icon_button(
    ui: &mut Ui,
    icon: Icon,
    label: &str,
    tint: Option<Color32>,
    enabled: bool,
) -> Response {
    let font = FontId::proportional(12.5);
    let visuals = ui.visuals().clone();
    let (bg, border, fg) = if !enabled {
        (
            visuals.widgets.inactive.weak_bg_fill,
            visuals.widgets.inactive.bg_stroke.color,
            visuals.gray_out(visuals.widgets.inactive.text_color()),
        )
    } else if let Some(t) = tint {
        (
            t.gamma_multiply(0.16),
            t.gamma_multiply(0.55),
            t.gamma_multiply(1.08),
        )
    } else {
        (
            visuals.widgets.inactive.weak_bg_fill,
            visuals.widgets.inactive.bg_stroke.color,
            visuals.widgets.inactive.text_color(),
        )
    };
    let pad_x = 9.0;
    let icon_box = 15.0;
    let gap = 6.0;
    let galley = if label.is_empty() {
        None
    } else {
        Some(ui.painter().layout_no_wrap(label.to_owned(), font, fg))
    };
    let text_w = galley.as_ref().map(|g| g.size().x).unwrap_or(0.0);
    let width = if label.is_empty() {
        30.0
    } else {
        pad_x * 2.0 + icon_box + gap + text_w
    };
    let height = 29.0;
    let sense = if enabled { Sense::click() } else { Sense::hover() };
    let (rect, response) = ui.allocate_exact_size(Vec2::new(width, height), sense);
    let hovered = enabled && response.hovered();
    let pressed = enabled && response.is_pointer_button_down_on();
    let fill = if pressed {
        border.gamma_multiply(0.55)
    } else if hovered {
        bg.gamma_multiply(1.35)
    } else {
        bg
    };
    let painter = ui.painter();
    painter.rect(
        rect,
        Rounding::same(6.0),
        fill,
        Stroke::new(1.0_f32, if hovered { border } else { border.gamma_multiply(0.65) }),
    );
    let icon_center = Pos2::new(rect.left() + pad_x + icon_box * 0.5, rect.center().y);
    icons::paint(painter, icon, icon_center, icon_box, fg);
    if let Some(galley) = galley {
        painter.galley(
            Pos2::new(
                rect.left() + pad_x + icon_box + gap,
                rect.center().y - galley.size().y * 0.5,
            ),
            galley,
            fg,
        );
    }
    if enabled {
        response.on_hover_cursor(egui::CursorIcon::PointingHand)
    } else {
        response
    }
}

pub fn icon_only_button(ui: &mut Ui, icon: Icon, tint: Option<Color32>, enabled: bool) -> Response {
    icon_button(ui, icon, "", tint, enabled)
}

/// Far-left activity rail button with an active accent bar.
pub fn activity_button(ui: &mut Ui, icon: Icon, active: bool, tooltip: &str) -> Response {
    let size = Vec2::new(40.0, 34.0);
    let (rect, response) = ui.allocate_exact_size(size, Sense::click());
    let visuals = ui.visuals().clone();
    let hovered = response.hovered();
    let painter = ui.painter();
    if active {
        painter.rect_filled(rect, Rounding::same(7.0), visuals.selection.bg_fill.gamma_multiply(0.55));
        painter.rect_filled(
            Rect::from_min_size(
                Pos2::new(rect.left() - 2.0, rect.top() + 7.0),
                Vec2::new(3.0, rect.height() - 14.0),
            ),
            Rounding::same(2.0),
            visuals.selection.stroke.color,
        );
    } else if hovered {
        painter.rect_filled(rect, Rounding::same(7.0), visuals.widgets.hovered.weak_bg_fill);
    }
    let color = if active {
        visuals.selection.stroke.color
    } else if hovered {
        visuals.widgets.hovered.text_color()
    } else {
        visuals.widgets.inactive.text_color().gamma_multiply(0.85)
    };
    icons::paint(painter, icon, rect.center(), 17.0, color);
    let response = response.on_hover_cursor(egui::CursorIcon::PointingHand);
    response.on_hover_text(tooltip)
}

/// Segmented control used for the Code / Real Rust / LLVM ASM selector.
pub fn segment(ui: &mut Ui, icon: Icon, label: &str, active: bool) -> Response {
    let font = FontId::proportional(12.0);
    let visuals = ui.visuals().clone();
    let fg = if active {
        visuals.selection.stroke.color
    } else {
        visuals.widgets.inactive.text_color().gamma_multiply(0.9)
    };
    let galley = ui.painter().layout_no_wrap(label.to_owned(), font, fg);
    let width = 10.0 + 14.0 + 5.0 + galley.size().x + 10.0;
    let (rect, response) = ui.allocate_exact_size(Vec2::new(width, 27.0), Sense::click());
    let hovered = response.hovered();
    let bg = if active {
        visuals.selection.bg_fill.gamma_multiply(0.70)
    } else if hovered {
        visuals.widgets.hovered.weak_bg_fill
    } else {
        Color32::TRANSPARENT
    };
    let painter = ui.painter();
    painter.rect(
        rect,
        Rounding::same(5.0),
        bg,
        Stroke::new(1.0_f32, if active { fg.gamma_multiply(0.5) } else { Color32::TRANSPARENT }),
    );
    icons::paint(
        painter,
        icon,
        Pos2::new(rect.left() + 10.0 + 7.0, rect.center().y),
        14.0,
        fg,
    );
    painter.galley(
        Pos2::new(
            rect.left() + 10.0 + 14.0 + 5.0,
            rect.center().y - galley.size().y * 0.5,
        ),
        galley,
        fg,
    );
    response.on_hover_cursor(egui::CursorIcon::PointingHand)
}

/// Small language badge (RX / RS / TOML / ASM / TXT).
pub fn badge(ui: &mut Ui, text: &str, fg: Color32, bg: Color32) -> Response {
    let galley = ui.painter().layout_no_wrap(
        text.to_owned(),
        FontId::new(10.0, egui::FontFamily::Monospace),
        fg,
    );
    let (rect, response) = ui.allocate_exact_size(
        Vec2::new(galley.size().x + 8.0, 16.0),
        Sense::hover(),
    );
    let painter = ui.painter();
    painter.rect_filled(rect, Rounding::same(3.0), bg);
    painter.galley(
        Pos2::new(rect.center().x - galley.size().x * 0.5, rect.center().y - galley.size().y * 0.5),
        galley,
        fg,
    );
    response
}

pub fn section_label(ui: &mut Ui, text: &str) {
    ui.add_space(2.0);
    ui.label(
        RichText::new(text.to_uppercase())
            .font(FontId::proportional(10.5))
            .color(ui.visuals().weak_text_color())
            .extra_letter_spacing(0.8),
    );
    ui.add_space(1.0);
}

pub fn toolbar_separator(ui: &mut Ui) {
    let h = 22.0;
    let (rect, _) = ui.allocate_exact_size(Vec2::new(9.0, h), Sense::hover());
    ui.painter().line_segment(
        [
            Pos2::new(rect.center().x, rect.top()),
            Pos2::new(rect.center().x, rect.bottom()),
        ],
        Stroke::new(1.0_f32, ui.visuals().widgets.noninteractive.bg_stroke.color),
    );
}

pub fn metric_pill(ui: &mut Ui, icon: Icon, label: &str, value: &str, color: Color32) -> Response {
    let frame = egui::Frame::none()
        .fill(ui.visuals().faint_bg_color.gamma_multiply(0.75))
        .stroke(Stroke::new(
            1.0_f32,
            ui.visuals().widgets.noninteractive.bg_stroke.color,
        ))
        .rounding(Rounding::same(9.0))
        .inner_margin(Margin::symmetric(7.0, 3.0));
    frame
        .show(ui, |ui| {
            ui.horizontal(|ui| {
                ui.spacing_mut().item_spacing.x = 5.0;
                let (rect, _) = ui.allocate_exact_size(Vec2::splat(12.0), Sense::hover());
                icons::paint(ui.painter(), icon, rect.center(), 12.0, color);
                ui.label(
                    RichText::new(label)
                        .font(FontId::proportional(10.5))
                        .color(ui.visuals().weak_text_color()),
                );
                ui.label(
                    RichText::new(value)
                        .font(FontId::new(11.0, egui::FontFamily::Monospace))
                        .color(ui.visuals().widgets.inactive.text_color()),
                );
            });
        })
        .response
}

pub fn primary_button(ui: &mut Ui, icon: Icon, label: &str, color: Color32) -> Response {
    let font = FontId::proportional(13.0);
    let galley = ui
        .painter()
        .layout_no_wrap(label.to_owned(), font, Color32::WHITE);
    let width = 16.0 + 16.0 + 7.0 + galley.size().x + 16.0;
    let (rect, response) = ui.allocate_exact_size(Vec2::new(width, 32.0), Sense::click());
    let hovered = response.hovered();
    let fill = if hovered { color.gamma_multiply(1.12) } else { color };
    let painter = ui.painter();
    painter.rect(
        rect,
        Rounding::same(6.0),
        fill,
        Stroke::new(1.0_f32, color.gamma_multiply(1.3)),
    );
    icons::paint(
        painter,
        icon,
        Pos2::new(rect.left() + 16.0 + 8.0, rect.center().y),
        16.0,
        Color32::WHITE,
    );
    painter.galley(
        Pos2::new(
            rect.left() + 16.0 + 16.0 + 7.0,
            rect.center().y - galley.size().y * 0.5,
        ),
        galley,
        Color32::WHITE,
    );
    response.on_hover_cursor(egui::CursorIcon::PointingHand)
}

/// Draw an opaque rounded card behind an area.
pub fn card_frame(pal: &crate::theme::ThemePalette) -> egui::Frame {
    egui::Frame::none()
        .fill(pal.card_bg)
        .stroke(Stroke::new(1.0_f32, pal.border_soft))
        .rounding(Rounding::same(8.0))
        .inner_margin(Margin::same(10.0))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn workbench_never_crushes_editor() {
        for h in [600.0f32, 680.0, 768.0, 820.0, 900.0, 1080.0, 1440.0] {
            let max = workbench_max_height(h);
            assert!(max >= WORKBENCH_MIN);
            let chosen = clamp_workbench_height(210.0, h);
            assert!(chosen >= WORKBENCH_MIN);
            assert!(chosen <= max);
            let editor = h - CHROME_HEIGHT - chosen;
            assert!(
                editor >= EDITOR_MIN_HEIGHT - 0.01,
                "editor {editor} < {EDITOR_MIN_HEIGHT} for {h} with workbench {chosen}"
            );
        }
    }

    #[test]
    fn workbench_clamps_small_and_huge_requests() {
        assert_eq!(clamp_workbench_height(10.0, 820.0), WORKBENCH_MIN);
        assert!(clamp_workbench_height(10_000.0, 820.0) <= workbench_max_height(820.0));
        assert_eq!(clamp_workbench_height(210.0, 820.0), 210.0);
    }

    #[test]
    fn byte_formatting_is_stable() {
        assert_eq!(pretty_bytes(512), "512 B");
        assert_eq!(pretty_bytes(2048), "2.0 KB");
        assert_eq!(pretty_bytes(3 * 1024 * 1024), "3.00 MB");
    }
}
