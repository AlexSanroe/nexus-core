//! Four locked-in professional themes for RUNEX Studio.
//!
//! Every theme supplies a complete palette. [`ThemePalette::apply`] writes the
//! same style into both egui theme slots and pins the theme preference, so an
//! OS light/dark switch can never mix two visual worlds (for example a light
//! menu over a dark editor).

use egui::{Color32, FontFamily, FontId, Margin, Rounding, Shadow, Stroke, Style, TextStyle, Vec2};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum ThemeKind {
    RunexObsidian,
    VsDarkPlus,
    ZedOneDark,
    SpyderLight,
}

impl ThemeKind {
    pub const ALL: [ThemeKind; 4] = [
        ThemeKind::RunexObsidian,
        ThemeKind::VsDarkPlus,
        ThemeKind::ZedOneDark,
        ThemeKind::SpyderLight,
    ];

    pub fn name(self) -> &'static str {
        match self {
            ThemeKind::RunexObsidian => "RUNEX Obsidian",
            ThemeKind::VsDarkPlus => "VS Dark+",
            ThemeKind::ZedOneDark => "Zed One Dark",
            ThemeKind::SpyderLight => "Spyder Light",
        }
    }

    pub fn is_dark(self) -> bool {
        !matches!(self, ThemeKind::SpyderLight)
    }

    pub fn palette(self) -> ThemePalette {
        match self {
            ThemeKind::RunexObsidian => ThemePalette {
                is_dark: true,
                app_bg: rgb(8, 11, 17),
                menubar_bg: rgb(12, 16, 24),
                toolbar_bg: rgb(15, 20, 30),
                activity_bg: rgb(10, 14, 21),
                sidebar_bg: rgb(14, 19, 28),
                editor_bg: rgb(10, 14, 21),
                gutter_bg: rgb(12, 17, 25),
                tabbar_bg: rgb(13, 17, 26),
                tab_active_bg: rgb(10, 14, 21),
                terminal_bg: rgb(7, 10, 16),
                card_bg: rgb(20, 27, 39),
                input_bg: rgb(11, 16, 24),
                hover_bg: rgb(29, 39, 55),
                selected_bg: rgb(24, 52, 82),
                border: rgb(34, 44, 61),
                border_soft: rgb(24, 32, 46),
                accent: rgb(56, 189, 248),
                accent_dim: rgb(24, 90, 120),
                orange: rgb(249, 115, 22),
                orange_dim: rgb(120, 62, 24),
                success: rgb(74, 222, 128),
                warning: rgb(250, 204, 21),
                danger: rgb(248, 113, 113),
                status_bg: rgb(16, 53, 92),
                status_fg: rgb(226, 240, 255),
                text: rgb(229, 236, 247),
                text_muted: rgb(139, 152, 174),
                text_dim: rgb(91, 104, 125),
                syntax_keyword: rgb(255, 123, 114),
                syntax_type: rgb(121, 192, 255),
                syntax_string: rgb(165, 214, 132),
                syntax_number: rgb(242, 183, 121),
                syntax_comment: rgb(106, 124, 148),
                syntax_function: rgb(210, 168, 255),
                syntax_macro: rgb(56, 189, 248),
                syntax_punct: rgb(137, 151, 173),
                syntax_var: rgb(229, 236, 247),
                syntax_directive: rgb(249, 168, 76),
            },
            ThemeKind::VsDarkPlus => ThemePalette {
                is_dark: true,
                app_bg: rgb(24, 24, 24),
                menubar_bg: rgb(37, 37, 38),
                toolbar_bg: rgb(31, 31, 31),
                activity_bg: rgb(24, 24, 24),
                sidebar_bg: rgb(37, 37, 38),
                editor_bg: rgb(30, 30, 30),
                gutter_bg: rgb(30, 30, 30),
                tabbar_bg: rgb(37, 37, 38),
                tab_active_bg: rgb(30, 30, 30),
                terminal_bg: rgb(20, 20, 20),
                card_bg: rgb(45, 45, 48),
                input_bg: rgb(28, 28, 30),
                hover_bg: rgb(50, 50, 54),
                selected_bg: rgb(9, 71, 113),
                border: rgb(60, 60, 64),
                border_soft: rgb(46, 46, 50),
                accent: rgb(0, 122, 204),
                accent_dim: rgb(14, 99, 156),
                orange: rgb(235, 130, 58),
                orange_dim: rgb(122, 70, 35),
                success: rgb(78, 201, 176),
                warning: rgb(220, 220, 170),
                danger: rgb(244, 135, 113),
                status_bg: rgb(0, 122, 204),
                status_fg: rgb(255, 255, 255),
                text: rgb(212, 212, 212),
                text_muted: rgb(138, 138, 142),
                text_dim: rgb(94, 94, 98),
                syntax_keyword: rgb(197, 134, 192),
                syntax_type: rgb(78, 201, 176),
                syntax_string: rgb(206, 145, 120),
                syntax_number: rgb(181, 206, 168),
                syntax_comment: rgb(106, 153, 85),
                syntax_function: rgb(220, 220, 170),
                syntax_macro: rgb(86, 156, 214),
                syntax_punct: rgb(212, 212, 212),
                syntax_var: rgb(156, 220, 254),
                syntax_directive: rgb(86, 156, 214),
            },
            ThemeKind::ZedOneDark => ThemePalette {
                is_dark: true,
                app_bg: rgb(27, 30, 36),
                menubar_bg: rgb(29, 32, 39),
                toolbar_bg: rgb(33, 37, 43),
                activity_bg: rgb(27, 30, 36),
                sidebar_bg: rgb(33, 37, 43),
                editor_bg: rgb(40, 44, 52),
                gutter_bg: rgb(37, 41, 49),
                tabbar_bg: rgb(33, 37, 43),
                tab_active_bg: rgb(40, 44, 52),
                terminal_bg: rgb(28, 31, 38),
                card_bg: rgb(44, 49, 60),
                input_bg: rgb(30, 34, 42),
                hover_bg: rgb(53, 59, 72),
                selected_bg: rgb(56, 72, 102),
                border: rgb(58, 64, 78),
                border_soft: rgb(46, 51, 62),
                accent: rgb(97, 175, 239),
                accent_dim: rgb(52, 96, 132),
                orange: rgb(229, 152, 102),
                orange_dim: rgb(116, 78, 53),
                success: rgb(152, 195, 121),
                warning: rgb(229, 192, 123),
                danger: rgb(224, 108, 117),
                status_bg: rgb(45, 52, 66),
                status_fg: rgb(220, 226, 238),
                text: rgb(208, 214, 226),
                text_muted: rgb(130, 140, 160),
                text_dim: rgb(88, 96, 112),
                syntax_keyword: rgb(198, 120, 221),
                syntax_type: rgb(229, 192, 123),
                syntax_string: rgb(152, 195, 121),
                syntax_number: rgb(209, 154, 102),
                syntax_comment: rgb(106, 115, 133),
                syntax_function: rgb(97, 175, 239),
                syntax_macro: rgb(86, 182, 194),
                syntax_punct: rgb(171, 178, 191),
                syntax_var: rgb(224, 108, 117),
                syntax_directive: rgb(198, 120, 221),
            },
            ThemeKind::SpyderLight => ThemePalette {
                is_dark: false,
                app_bg: rgb(232, 236, 244),
                menubar_bg: rgb(232, 236, 244),
                toolbar_bg: rgb(240, 243, 249),
                activity_bg: rgb(224, 230, 240),
                sidebar_bg: rgb(245, 247, 251),
                editor_bg: rgb(255, 255, 255),
                gutter_bg: rgb(247, 249, 252),
                tabbar_bg: rgb(236, 240, 248),
                tab_active_bg: rgb(255, 255, 255),
                terminal_bg: rgb(250, 251, 253),
                card_bg: rgb(238, 242, 249),
                input_bg: rgb(255, 255, 255),
                hover_bg: rgb(222, 230, 244),
                selected_bg: rgb(204, 224, 252),
                border: rgb(203, 212, 227),
                border_soft: rgb(222, 228, 238),
                accent: rgb(14, 102, 208),
                accent_dim: rgb(126, 170, 224),
                orange: rgb(216, 92, 20),
                orange_dim: rgb(240, 190, 155),
                success: rgb(22, 136, 66),
                warning: rgb(166, 108, 8),
                danger: rgb(204, 42, 52),
                status_bg: rgb(18, 96, 198),
                status_fg: rgb(255, 255, 255),
                text: rgb(26, 32, 44),
                text_muted: rgb(96, 108, 128),
                text_dim: rgb(139, 148, 166),
                syntax_keyword: rgb(160, 32, 160),
                syntax_type: rgb(38, 90, 160),
                syntax_string: rgb(16, 120, 64),
                syntax_number: rgb(160, 80, 0),
                syntax_comment: rgb(120, 130, 145),
                syntax_function: rgb(72, 60, 180),
                syntax_macro: rgb(0, 110, 150),
                syntax_punct: rgb(80, 88, 102),
                syntax_var: rgb(26, 32, 44),
                syntax_directive: rgb(150, 76, 0),
            },
        }
    }
}

fn rgb(r: u8, g: u8, b: u8) -> Color32 {
    Color32::from_rgb(r, g, b)
}

#[derive(Clone, Copy, Debug)]
pub struct ThemePalette {
    pub is_dark: bool,
    pub app_bg: Color32,
    pub menubar_bg: Color32,
    pub toolbar_bg: Color32,
    pub activity_bg: Color32,
    pub sidebar_bg: Color32,
    pub editor_bg: Color32,
    pub gutter_bg: Color32,
    pub tabbar_bg: Color32,
    pub tab_active_bg: Color32,
    pub terminal_bg: Color32,
    pub card_bg: Color32,
    pub input_bg: Color32,
    pub hover_bg: Color32,
    pub selected_bg: Color32,
    pub border: Color32,
    pub border_soft: Color32,
    pub accent: Color32,
    pub accent_dim: Color32,
    pub orange: Color32,
    pub orange_dim: Color32,
    pub success: Color32,
    pub warning: Color32,
    pub danger: Color32,
    pub status_bg: Color32,
    pub status_fg: Color32,
    pub text: Color32,
    pub text_muted: Color32,
    pub text_dim: Color32,
    pub syntax_keyword: Color32,
    pub syntax_type: Color32,
    pub syntax_string: Color32,
    pub syntax_number: Color32,
    pub syntax_comment: Color32,
    pub syntax_function: Color32,
    pub syntax_macro: Color32,
    pub syntax_punct: Color32,
    pub syntax_var: Color32,
    pub syntax_directive: Color32,
}

impl ThemePalette {
    pub fn code_font(&self) -> FontId {
        FontId::new(13.0, FontFamily::Monospace)
    }

    pub fn ui_font(&self) -> FontId {
        FontId::new(13.0, FontFamily::Proportional)
    }

    /// Install this palette into both egui theme slots and pin the preference.
    pub fn apply(&self, ctx: &egui::Context) {
        let mut style = Style::default();
        style.visuals = self.visuals();
        style.spacing.item_spacing = Vec2::new(8.0, 6.0);
        style.spacing.button_padding = Vec2::new(9.0, 4.0);
        style.spacing.interact_size = Vec2::new(36.0, 24.0);
        style.spacing.indent = 16.0;
        style.spacing.menu_margin = Margin::same(6.0);
        style.spacing.window_margin = Margin::same(10.0);
        style.spacing.scroll = egui::style::ScrollStyle::solid();
        style.spacing.scroll.bar_width = 9.0;
        style.spacing.scroll.floating = false;
        style.spacing.scroll.bar_inner_margin = 2.0;
        style.spacing.scroll.bar_outer_margin = 1.0;
        style.spacing.scroll.foreground_color = true;
        style.animation_time = 0.10;
        style.text_styles.insert(TextStyle::Small, FontId::proportional(11.0));
        style.text_styles.insert(TextStyle::Body, FontId::proportional(13.0));
        style.text_styles.insert(TextStyle::Button, FontId::proportional(13.0));
        style.text_styles.insert(TextStyle::Heading, FontId::proportional(17.0));
        style.text_styles.insert(TextStyle::Monospace, FontId::monospace(13.0));

        let theme = if self.is_dark {
            egui::Theme::Dark
        } else {
            egui::Theme::Light
        };
        ctx.set_style_of(theme, style.clone());
        ctx.set_style_of(
            if self.is_dark {
                egui::Theme::Light
            } else {
                egui::Theme::Dark
            },
            style,
        );
        ctx.set_theme(if self.is_dark {
            egui::ThemePreference::Dark
        } else {
            egui::ThemePreference::Light
        });
    }

    fn visuals(&self) -> egui::Visuals {
        let mut v = if self.is_dark {
            egui::Visuals::dark()
        } else {
            egui::Visuals::light()
        };
        v.dark_mode = self.is_dark;
        v.override_text_color = None;
        v.panel_fill = self.sidebar_bg;
        v.window_fill = self.card_bg;
        v.window_stroke = Stroke::new(1.0_f32, self.border);
        v.window_rounding = Rounding::same(8.0);
        v.menu_rounding = Rounding::same(7.0);
        v.window_shadow = Shadow {
            offset: Vec2::new(0.0, 8.0),
            blur: 24.0,
            spread: 0.0,
            color: Color32::from_black_alpha(if self.is_dark { 120 } else { 40 }),
        };
        v.popup_shadow = v.window_shadow;
        v.extreme_bg_color = self.input_bg;
        v.code_bg_color = self.input_bg;
        v.faint_bg_color = self.card_bg;
        v.hyperlink_color = self.accent;
        v.warn_fg_color = self.warning;
        v.error_fg_color = self.danger;
        v.striped = false;
        v.button_frame = true;
        v.collapsing_header_frame = false;
        v.indent_has_left_vline = true;
        v.interact_cursor = Some(egui::CursorIcon::PointingHand);
        v.selection.bg_fill = self.accent.gamma_multiply(0.30);
        v.selection.stroke = Stroke::new(1.0_f32, self.accent);

        let base = egui::style::WidgetVisuals {
            bg_fill: self.card_bg,
            weak_bg_fill: self.card_bg,
            bg_stroke: Stroke::new(1.0_f32, self.border_soft),
            rounding: Rounding::same(5.0),
            fg_stroke: Stroke::new(1.0_f32, self.text),
            expansion: 0.0,
        };
        v.widgets.noninteractive = egui::style::WidgetVisuals {
            bg_fill: self.sidebar_bg,
            weak_bg_fill: self.sidebar_bg,
            bg_stroke: Stroke::new(1.0_f32, self.border),
            rounding: Rounding::same(5.0),
            fg_stroke: Stroke::new(1.0_f32, self.text),
            expansion: 0.0,
        };
        v.widgets.inactive = base;
        v.widgets.hovered = egui::style::WidgetVisuals {
            bg_fill: self.hover_bg,
            weak_bg_fill: self.hover_bg,
            bg_stroke: Stroke::new(1.0_f32, self.border),
            rounding: Rounding::same(5.0),
            fg_stroke: Stroke::new(1.0_f32, self.text),
            expansion: 0.0,
        };
        v.widgets.active = egui::style::WidgetVisuals {
            bg_fill: self.selected_bg,
            weak_bg_fill: self.selected_bg,
            bg_stroke: Stroke::new(1.0_f32, self.accent),
            rounding: Rounding::same(5.0),
            fg_stroke: Stroke::new(1.0_f32, self.text),
            expansion: 0.0,
        };
        v.widgets.open = v.widgets.active;
        v
    }

    pub fn status_fg_muted(&self) -> Color32 {
        self.status_fg.gamma_multiply(0.72)
    }
}
