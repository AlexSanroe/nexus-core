//! Crisp GPU-painted vector icons. No icon fonts and no Unicode glyphs are
//! used anywhere, so the UI can never show a missing-glyph square.

use egui::{Color32, Painter, Pos2, Rect, Shape, Stroke, Vec2};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Icon {
    Explorer,
    Search,
    Variables,
    Templates,
    Crates,
    Binary,
    Outline,
    Run,
    Stop,
    Build,
    Save,
    NewFile,
    OpenFolder,
    Folder,
    FolderOpen,
    File,
    Close,
    Plus,
    ChevronRight,
    ChevronDown,
    ChevronUp,
    Refresh,
    Trash,
    Rename,
    Copy,
    Check,
    Warning,
    Error,
    Info,
    Terminal,
    Cpu,
    Clock,
    Package,
    Download,
    Undo,
    Redo,
    Find,
    Replace,
    Palette,
    Command,
    Help,
    Settings,
    Wrench,
    Asm,
    Split,
    Sparkle,
    Globe,
    Bug,
}

pub fn paint(painter: &Painter, icon: Icon, center: Pos2, size: f32, color: Color32) {
    let u = size / 16.0;
    let p = |x: f32, y: f32| Pos2::new(center.x + (x - 8.0) * u, center.y + (y - 8.0) * u);
    let line = |a: (f32, f32), b: (f32, f32), w: f32| {
        painter.line_segment([p(a.0, a.1), p(b.0, b.1)], Stroke::new(w * u.max(0.7), color));
    };
    let poly = |pts: Vec<(f32, f32)>, closed: bool, w: f32| {
        let mut v: Vec<Pos2> = pts.iter().map(|&(x, y)| p(x, y)).collect();
        if closed {
            v.push(v[0]);
        }
        painter.add(Shape::line(v, Stroke::new(w * u.max(0.7), color)));
    };
    let poly_fill = |pts: Vec<(f32, f32)>| {
        let v: Vec<Pos2> = pts.iter().map(|&(x, y)| p(x, y)).collect();
        painter.add(Shape::convex_polygon(v, color, Stroke::NONE));
    };
    let circle = |cx: f32, cy: f32, r: f32, w: f32| {
        painter.circle_stroke(p(cx, cy), r * u, Stroke::new(w * u.max(0.7), color));
    };
    let dot = |cx: f32, cy: f32, r: f32| {
        painter.circle_filled(p(cx, cy), r * u, color);
    };
    let rrect = |x0: f32, y0: f32, x1: f32, y1: f32, r: f32, w: f32| {
        painter.rect_stroke(
            Rect::from_min_max(p(x0, y0), p(x1, y1)),
            egui::Rounding::same(r * u),
            Stroke::new(w * u.max(0.7), color),
        );
    };
    let rfill = |x0: f32, y0: f32, x1: f32, y1: f32, r: f32| {
        painter.rect_filled(
            Rect::from_min_max(p(x0, y0), p(x1, y1)),
            egui::Rounding::same(r * u),
            color,
        );
    };

    match icon {
        Icon::Explorer => {
            poly(vec![(2.0, 5.0), (2.0, 12.5), (13.5, 12.5), (13.5, 5.5), (8.2, 5.5), (7.0, 3.8), (2.0, 3.8)], true, 1.4);
        }
        Icon::Search => {
            circle(7.0, 7.0, 3.8, 1.5);
            line((9.8, 9.8), (13.2, 13.2), 1.6);
        }
        Icon::Variables => {
            rrect(2.5, 2.5, 7.0, 7.0, 1.0, 1.3);
            rrect(9.0, 2.5, 13.5, 7.0, 1.0, 1.3);
            rrect(2.5, 9.0, 7.0, 13.5, 1.0, 1.3);
            line((9.5, 10.0), (13.0, 10.0), 1.3);
            line((9.5, 12.5), (13.0, 12.5), 1.3);
        }
        Icon::Templates => {
            rrect(2.2, 2.2, 7.2, 7.2, 1.0, 1.3);
            rrect(8.8, 2.2, 13.8, 7.2, 1.0, 1.3);
            rrect(2.2, 8.8, 7.2, 13.8, 1.0, 1.3);
            rrect(8.8, 8.8, 13.8, 13.8, 1.0, 1.3);
        }
        Icon::Crates => {
            poly(vec![(2.5, 5.0), (8.0, 2.0), (13.5, 5.0), (13.5, 11.0), (8.0, 14.0), (2.5, 11.0)], true, 1.3);
            line((2.5, 5.0), (8.0, 8.0), 1.2);
            line((13.5, 5.0), (8.0, 8.0), 1.2);
            line((8.0, 8.0), (8.0, 14.0), 1.2);
        }
        Icon::Binary => {
            rrect(4.5, 4.5, 11.5, 11.5, 1.0, 1.4);
            line((2.5, 6.5), (4.5, 6.5), 1.2);
            line((2.5, 9.5), (4.5, 9.5), 1.2);
            line((11.5, 6.5), (13.5, 6.5), 1.2);
            line((11.5, 9.5), (13.5, 9.5), 1.2);
            line((6.5, 2.5), (6.5, 4.5), 1.2);
            line((9.5, 2.5), (9.5, 4.5), 1.2);
            line((6.5, 11.5), (6.5, 13.5), 1.2);
            line((9.5, 11.5), (9.5, 13.5), 1.2);
            dot(8.0, 8.0, 1.2);
        }
        Icon::Outline => {
            line((3.0, 3.5), (13.0, 3.5), 1.3);
            line((5.5, 6.5), (13.0, 6.5), 1.3);
            line((5.5, 9.5), (13.0, 9.5), 1.3);
            line((5.5, 12.5), (11.0, 12.5), 1.3);
            line((3.0, 6.5), (3.0, 6.6), 1.8);
            line((3.0, 9.5), (3.0, 9.6), 1.8);
            line((3.0, 12.5), (3.0, 12.6), 1.8);
        }
        Icon::Run => {
            poly_fill(vec![(4.5, 2.8), (13.0, 8.0), (4.5, 13.2)]);
        }
        Icon::Stop => {
            rfill(4.0, 4.0, 12.0, 12.0, 1.0);
        }
        Icon::Build => {
            line((3.0, 12.8), (9.0, 6.8), 1.6);
            line((7.6, 4.6), (11.4, 8.4), 3.4);
            poly(vec![(10.3, 3.0), (13.0, 5.7), (11.5, 7.2), (8.8, 4.5)], true, 1.2);
            line((3.0, 12.8), (2.2, 13.6), 1.2);
        }
        Icon::Save => {
            poly(vec![(2.8, 2.8), (11.0, 2.8), (13.2, 5.0), (13.2, 13.2), (2.8, 13.2)], true, 1.3);
            rrect(5.0, 2.8, 10.5, 6.0, 0.5, 1.1);
            rrect(4.6, 8.6, 11.4, 13.2, 0.5, 1.1);
        }
        Icon::NewFile => {
            poly(vec![(3.5, 2.0), (9.5, 2.0), (12.5, 5.0), (12.5, 14.0), (3.5, 14.0)], true, 1.3);
            poly(vec![(9.5, 2.0), (9.5, 5.0), (12.5, 5.0)], false, 1.2);
            line((8.0, 8.0), (8.0, 12.0), 1.8);
            line((6.0, 10.0), (10.0, 10.0), 1.8);
        }
        Icon::OpenFolder => {
            poly(vec![(2.0, 5.0), (2.0, 12.5), (13.5, 12.5), (13.5, 6.0), (8.2, 6.0), (7.0, 4.2), (2.0, 4.2)], true, 1.3);
            line((4.0, 10.0), (10.5, 10.0), 1.2);
            line((9.0, 8.0), (11.2, 10.0), 1.2);
            line((9.0, 12.0), (11.2, 10.0), 1.2);
        }
        Icon::Folder => {
            poly(vec![(2.0, 4.5), (7.0, 4.5), (8.2, 6.2), (13.5, 6.2), (13.5, 12.5), (2.0, 12.5)], true, 1.4);
        }
        Icon::FolderOpen => {
            poly(vec![(1.8, 5.0), (2.5, 12.5), (14.0, 12.5), (12.2, 6.2), (7.2, 6.2), (6.2, 4.4), (1.8, 4.4)], true, 1.3);
        }
        Icon::File => {
            poly(vec![(3.5, 2.0), (9.5, 2.0), (12.5, 5.0), (12.5, 14.0), (3.5, 14.0)], true, 1.3);
            poly(vec![(9.5, 2.0), (9.5, 5.0), (12.5, 5.0)], false, 1.2);
        }
        Icon::Close => {
            line((4.0, 4.0), (12.0, 12.0), 1.5);
            line((12.0, 4.0), (4.0, 12.0), 1.5);
        }
        Icon::Plus => {
            line((8.0, 3.0), (8.0, 13.0), 1.6);
            line((3.0, 8.0), (13.0, 8.0), 1.6);
        }
        Icon::ChevronRight => {
            poly(vec![(6.0, 3.5), (10.5, 8.0), (6.0, 12.5)], false, 1.6);
        }
        Icon::ChevronDown => {
            poly(vec![(3.5, 6.0), (8.0, 10.5), (12.5, 6.0)], false, 1.6);
        }
        Icon::ChevronUp => {
            poly(vec![(3.5, 10.0), (8.0, 5.5), (12.5, 10.0)], false, 1.6);
        }
        Icon::Refresh => {
            poly(vec![(12.5, 8.0), (12.4, 5.5), (10.8, 3.7), (8.5, 3.1), (6.2, 3.7), (4.5, 5.5)], false, 1.5);
            poly(vec![(12.8, 3.0), (12.5, 5.6), (10.0, 5.3)], false, 1.5);
        }
        Icon::Trash => {
            line((3.0, 4.5), (13.0, 4.5), 1.4);
            poly(vec![(5.0, 4.5), (5.6, 13.5), (10.4, 13.5), (11.0, 4.5)], false, 1.3);
            line((6.5, 2.5), (9.5, 2.5), 1.3);
            line((6.6, 6.5), (6.9, 11.5), 1.0);
            line((9.4, 6.5), (9.1, 11.5), 1.0);
        }
        Icon::Rename => {
            poly(vec![(3.0, 13.0), (4.0, 9.5), (10.5, 3.0), (13.0, 5.5), (6.5, 12.0)], true, 1.3);
            line((9.5, 4.0), (12.0, 6.5), 1.2);
        }
        Icon::Copy => {
            rrect(2.5, 2.5, 9.0, 9.0, 1.0, 1.3);
            rrect(5.5, 5.5, 13.0, 13.0, 1.0, 1.3);
        }
        Icon::Check => {
            poly(vec![(2.8, 8.2), (6.5, 12.0), (13.2, 4.5)], false, 1.8);
        }
        Icon::Warning => {
            poly(vec![(8.0, 2.5), (14.0, 13.0), (2.0, 13.0)], true, 1.4);
            line((8.0, 6.0), (8.0, 9.4), 1.4);
            dot(8.0, 11.4, 1.0);
        }
        Icon::Error => {
            circle(8.0, 8.0, 5.8, 1.4);
            line((5.8, 5.8), (10.2, 10.2), 1.4);
            line((10.2, 5.8), (5.8, 10.2), 1.4);
        }
        Icon::Info => {
            circle(8.0, 8.0, 5.8, 1.4);
            dot(8.0, 4.8, 0.9);
            line((8.0, 7.0), (8.0, 11.4), 1.3);
        }
        Icon::Terminal => {
            rrect(1.8, 3.0, 14.2, 13.0, 1.2, 1.3);
            poly(vec![(4.0, 6.0), (6.5, 8.0), (4.0, 10.0)], false, 1.3);
            line((8.0, 10.0), (11.8, 10.0), 1.3);
        }
        Icon::Cpu => {
            rrect(4.0, 4.0, 12.0, 12.0, 1.0, 1.4);
            rrect(6.2, 6.2, 9.8, 9.8, 0.5, 1.0);
            for k in [5.5f32, 8.0, 10.5] {
                line((k, 1.6), (k, 4.0), 1.0);
                line((k, 12.0), (k, 14.4), 1.0);
                line((1.6, k), (4.0, k), 1.0);
                line((12.0, k), (14.4, k), 1.0);
            }
        }
        Icon::Clock => {
            circle(8.0, 8.0, 5.8, 1.4);
            line((8.0, 4.5), (8.0, 8.0), 1.3);
            line((8.0, 8.0), (10.8, 9.7), 1.3);
        }
        Icon::Package => {
            rrect(3.0, 5.0, 13.0, 12.5, 0.8, 1.3);
            line((2.5, 5.0), (13.5, 5.0), 1.3);
            line((8.0, 5.0), (8.0, 12.5), 1.0);
            rrect(6.0, 2.5, 10.0, 5.0, 0.5, 1.1);
        }
        Icon::Download => {
            line((8.0, 2.5), (8.0, 9.8), 1.5);
            poly(vec![(5.0, 7.0), (8.0, 10.0), (11.0, 7.0)], false, 1.5);
            poly(vec![(3.0, 11.0), (3.0, 13.2), (13.0, 13.2), (13.0, 11.0)], false, 1.3);
        }
        Icon::Undo => {
            poly(vec![(5.0, 5.5), (2.8, 8.0), (5.0, 10.5)], false, 1.4);
            poly(vec![(3.0, 8.0), (9.0, 8.0), (12.0, 9.5), (12.8, 12.5)], false, 1.3);
        }
        Icon::Redo => {
            poly(vec![(11.0, 5.5), (13.2, 8.0), (11.0, 10.5)], false, 1.4);
            poly(vec![(13.0, 8.0), (7.0, 8.0), (4.0, 9.5), (3.2, 12.5)], false, 1.3);
        }
        Icon::Find => {
            circle(6.8, 6.8, 3.8, 1.5);
            line((9.6, 9.6), (13.2, 13.2), 1.6);
        }
        Icon::Replace => {
            circle(6.0, 6.0, 3.2, 1.4);
            line((8.4, 8.4), (11.0, 11.0), 1.4);
            line((12.0, 6.0), (14.0, 6.0), 1.2);
            poly(vec![(12.6, 4.6), (14.2, 6.0), (12.6, 7.4)], false, 1.2);
        }
        Icon::Palette => {
            circle(8.0, 8.0, 5.8, 1.3);
            dot(5.8, 6.0, 1.0);
            dot(9.6, 5.2, 1.0);
            dot(10.8, 8.8, 1.0);
            dot(6.8, 10.6, 1.0);
            dot(8.0, 8.0, 0.9);
        }
        Icon::Command => {
            rrect(2.5, 4.0, 13.5, 12.0, 1.2, 1.3);
            line((5.5, 6.5), (5.5, 6.6), 1.5);
            line((8.0, 6.5), (8.0, 6.6), 1.5);
            line((10.5, 6.5), (10.5, 6.6), 1.5);
            line((5.0, 9.0), (11.0, 9.0), 1.2);
        }
        Icon::Help => {
            circle(8.0, 8.0, 5.8, 1.4);
            poly(vec![(6.2, 6.2), (7.2, 5.2), (8.9, 5.2), (10.0, 6.4), (9.8, 7.6), (8.3, 8.4), (8.2, 9.5)], false, 1.2);
            dot(8.2, 11.4, 0.9);
        }
        Icon::Settings => {
            circle(8.0, 8.0, 2.5, 1.4);
            for k in 0..8 {
                let a = k as f32 * std::f32::consts::TAU / 8.0;
                let (s, c) = a.sin_cos();
                line((8.0 + c * 4.4, 8.0 + s * 4.4), (8.0 + c * 5.9, 8.0 + s * 5.9), 1.2);
            }
        }
        Icon::Wrench => {
            line((4.0, 12.5), (9.5, 7.0), 1.7);
            circle(11.2, 4.8, 2.2, 1.6);
            line((9.8, 6.2), (12.6, 3.4), 1.2);
        }
        Icon::Asm => {
            poly(vec![(5.5, 4.0), (2.0, 8.0), (5.5, 12.0)], false, 1.5);
            poly(vec![(10.5, 4.0), (14.0, 8.0), (10.5, 12.0)], false, 1.5);
            line((9.2, 3.5), (6.8, 12.5), 1.2);
        }
        Icon::Split => {
            rrect(1.8, 2.5, 7.3, 13.5, 1.0, 1.3);
            rrect(8.7, 2.5, 14.2, 13.5, 1.0, 1.3);
        }
        Icon::Sparkle => {
            poly_fill(vec![(8.0, 1.8), (9.4, 6.6), (14.2, 8.0), (9.4, 9.4), (8.0, 14.2), (6.6, 9.4), (1.8, 8.0), (6.6, 6.6)]);
        }
        Icon::Globe => {
            circle(8.0, 8.0, 5.8, 1.3);
            line((2.2, 8.0), (13.8, 8.0), 1.1);
            line((8.0, 2.2), (8.0, 13.8), 1.1);
            poly(vec![(8.0, 2.2), (5.6, 8.0), (8.0, 13.8)], false, 1.0);
            poly(vec![(8.0, 2.2), (10.4, 8.0), (8.0, 13.8)], false, 1.0);
        }
        Icon::Bug => {
            rrect(5.0, 5.0, 11.0, 12.5, 3.0, 1.3);
            line((8.0, 5.0), (8.0, 2.5), 1.2);
            line((5.5, 2.5), (5.5, 2.6), 1.6);
            line((10.5, 2.5), (10.5, 2.6), 1.6);
            line((5.0, 7.5), (2.0, 6.0), 1.2);
            line((11.0, 7.5), (14.0, 6.0), 1.2);
            line((5.0, 10.0), (2.0, 11.5), 1.2);
            line((11.0, 10.0), (14.0, 11.5), 1.2);
        }
    }
}

pub fn icon_size_for(icon: Icon) -> Vec2 {
    let _ = icon;
    Vec2::splat(16.0)
}
