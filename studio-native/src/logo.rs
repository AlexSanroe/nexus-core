//! The RUNEX emblem: a geometric RX monogram in Rust orange and NEXUS cyan
//! on a deep obsidian hexagon. Used both as a live vector logo in the toolbar
//! and as a procedurally rendered taskbar/titlebar icon at runtime.

use egui::{Color32, IconData, Painter, Pos2, Rect, Shape, Stroke, Vec2};

pub const ORANGE: Color32 = Color32::from_rgb(249, 115, 22);
pub const CYAN: Color32 = Color32::from_rgb(56, 189, 248);
pub const OBSIDIAN: Color32 = Color32::from_rgb(10, 14, 22);

fn hexagon(center: Pos2, radius: f32) -> Vec<Pos2> {
    (0..6)
        .map(|i| {
            let a = -std::f32::consts::FRAC_PI_2 + i as f32 * std::f32::consts::TAU / 6.0;
            Pos2::new(center.x + a.cos() * radius, center.y + a.sin() * radius)
        })
        .collect()
}

fn glyph_lines(rect: Rect) -> (Vec<[Pos2; 2]>, Vec<[Pos2; 2]>) {
    let x = |v: f32| rect.center().x + v * rect.width() * 0.5;
    let y = |v: f32| rect.center().y + v * rect.height() * 0.5;
    let p = |a: f32, b: f32| Pos2::new(x(a), y(b));
    let r = vec![
        [p(-0.52, 0.35), p(-0.52, -0.35)],
        [p(-0.52, -0.35), p(-0.16, -0.35)],
        [p(-0.16, -0.35), p(-0.16, 0.02)],
        [p(-0.16, 0.02), p(-0.52, 0.02)],
        [p(-0.30, 0.02), p(-0.06, 0.35)],
    ];
    let xx = vec![
        [p(0.10, -0.35), p(0.54, 0.35)],
        [p(0.54, -0.35), p(0.10, 0.35)],
    ];
    (r, xx)
}

/// Paint the emblem into `rect` (normally square).
pub fn paint_logo(painter: &Painter, rect: Rect) {
    let radius = rect.width().min(rect.height()) * 0.5;
    if radius <= 0.5 {
        return;
    }
    let center = rect.center();
    let hex = hexagon(center, radius * 0.96);
    let glow = hexagon(center, radius);
    painter.add(Shape::convex_polygon(
        glow,
        Color32::from_rgba_unmultiplied(56, 189, 248, 16),
        Stroke::NONE,
    ));
    painter.add(Shape::convex_polygon(
        hex.clone(),
        OBSIDIAN,
        Stroke::new((radius * 0.075).max(1.2), ORANGE),
    ));
    // Cyan half of the rim (right side of the pointy-top hexagon).
    let w = (radius * 0.075).max(1.2);
    painter.line_segment([hex[0], hex[1]], Stroke::new(w, CYAN));
    painter.line_segment([hex[1], hex[2]], Stroke::new(w, CYAN));
    let (r_lines, x_lines) = glyph_lines(rect.shrink(radius * 0.14));
    let stroke_w = (radius * 0.11).max(1.1);
    for s in r_lines {
        painter.line_segment(s, Stroke::new(stroke_w, ORANGE));
    }
    for s in x_lines {
        painter.line_segment(s, Stroke::new(stroke_w, CYAN));
    }
}

/// Runtime icon for the title bar and taskbar (all platforms through eframe).
pub fn app_icon() -> IconData {
    const SIZE: usize = 64;
    let mut rgba = vec![0u8; SIZE * SIZE * 4];
    let half = SIZE as f32 * 0.5;
    for y in 0..SIZE {
        for x in 0..SIZE {
            let mut acc = [0.0f32; 4];
            for (sx, sy) in [(0.25, 0.25), (0.75, 0.25), (0.25, 0.75), (0.75, 0.75)] {
                let fx = (x as f32 + sx - half) / half;
                let fy = (y as f32 + sy - half) / half;
                let ax = fx.abs();
                let ay = fy.abs();
                let hex = (ax * 0.866 + ay * 0.5).max(ax) - 0.92;
                if hex > 0.02 {
                    continue;
                }
                let grad = ((fx - fy) * 0.5 + 1.0) * 0.5;
                let mut c = mix(OBSIDIAN, Color32::from_rgb(20, 28, 44), grad * 0.6);
                if hex > -0.08 {
                    let t = ((hex + 0.08) / 0.08).clamp(0.0, 1.0);
                    c = mix(c, mix(ORANGE, CYAN, grad), t);
                }
                let dr = [
                    (-0.52, 0.35, -0.52, -0.35),
                    (-0.52, -0.35, -0.16, -0.35),
                    (-0.16, -0.35, -0.16, 0.02),
                    (-0.16, 0.02, -0.52, 0.02),
                    (-0.30, 0.02, -0.06, 0.35),
                ]
                .into_iter()
                .map(|(ax0, ay0, bx0, by0)| segment_distance(fx, fy, ax0, ay0, bx0, by0))
                .fold(f32::INFINITY, f32::min);
                let dx = segment_distance(fx, fy, 0.10, -0.35, 0.54, 0.35)
                    .min(segment_distance(fx, fy, 0.54, -0.35, 0.10, 0.35));
                if dr < 0.09 {
                    c = mix(c, ORANGE, (1.0 - dr / 0.09).clamp(0.0, 1.0));
                }
                if dx < 0.09 {
                    c = mix(c, CYAN, (1.0 - dx / 0.09).clamp(0.0, 1.0));
                }
                acc[0] += c.r() as f32;
                acc[1] += c.g() as f32;
                acc[2] += c.b() as f32;
                acc[3] += 255.0;
            }
            let idx = (y * SIZE + x) * 4;
            rgba[idx] = (acc[0] / 4.0) as u8;
            rgba[idx + 1] = (acc[1] / 4.0) as u8;
            rgba[idx + 2] = (acc[2] / 4.0) as u8;
            rgba[idx + 3] = (acc[3] / 4.0) as u8;
        }
    }
    IconData {
        rgba,
        width: SIZE as u32,
        height: SIZE as u32,
    }
}

fn segment_distance(px: f32, py: f32, ax: f32, ay: f32, bx: f32, by: f32) -> f32 {
    let vx = bx - ax;
    let vy = by - ay;
    let wx = px - ax;
    let wy = py - ay;
    let c1 = vx * wx + vy * wy;
    if c1 <= 0.0 {
        return ((px - ax).powi(2) + (py - ay).powi(2)).sqrt();
    }
    let c2 = vx * vx + vy * vy;
    if c2 <= c1 {
        return ((px - bx).powi(2) + (py - by).powi(2)).sqrt();
    }
    let t = c1 / c2;
    let cx = ax + t * vx;
    let cy = ay + t * vy;
    ((px - cx).powi(2) + (py - cy).powi(2)).sqrt()
}

fn mix(a: Color32, b: Color32, t: f32) -> Color32 {
    let t = t.clamp(0.0, 1.0);
    Color32::from_rgb(
        (a.r() as f32 + (b.r() as f32 - a.r() as f32) * t) as u8,
        (a.g() as f32 + (b.g() as f32 - a.g() as f32) * t) as u8,
        (a.b() as f32 + (b.b() as f32 - a.b() as f32) * t) as u8,
    )
}

pub fn logo_size() -> Vec2 {
    Vec2::splat(30.0)
}
