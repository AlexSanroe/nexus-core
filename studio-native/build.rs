//! Build script for RUNEX Studio.
//!
//! Generates a multi-resolution Windows icon with the geometric RX emblem,
//! stores it under `assets/runex.ico`, and embeds it into the executable with
//! `windres` when the active target is Windows. On Linux/macOS the icon file is
//! still generated and used by the runtime `IconData` path.

use std::env;
use std::fs;
use std::path::PathBuf;
use std::process::Command;

const ORANGE: (f32, f32, f32) = (249.0, 115.0, 22.0);
const CYAN: (f32, f32, f32) = (56.0, 189.0, 248.0);
const OBSIDIAN: (f32, f32, f32) = (10.0, 14.0, 22.0);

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

fn mix(a: (f32, f32, f32), b: (f32, f32, f32), t: f32) -> (f32, f32, f32) {
    (
        a.0 + (b.0 - a.0) * t,
        a.1 + (b.1 - a.1) * t,
        a.2 + (b.2 - a.2) * t,
    )
}

/// Render the RUNEX emblem as straight-alpha RGBA at `size` x `size`.
fn render_emblem(size: usize) -> Vec<u8> {
    let mut rgba = vec![0u8; size * size * 4];
    let s = size as f32;
    let half = s * 0.5;
    // 3x3 supersampling for clean small icon entries.
    let samples = 3;
    for y in 0..size {
        for x in 0..size {
            let mut acc_r = 0.0f32;
            let mut acc_g = 0.0f32;
            let mut acc_b = 0.0f32;
            let mut acc_a = 0.0f32;
            for sy in 0..samples {
                for sx in 0..samples {
                    let fx = (x as f32 + (sx as f32 + 0.5) / samples as f32 - half) / half;
                    let fy = (y as f32 + (sy as f32 + 0.5) / samples as f32 - half) / half;
                    let ax = fx.abs();
                    let ay = fy.abs();
                    // Pointy-top hexagon, slightly chamfered.
                    let hex = (ax * 0.866 + ay * 0.5).max(ax) - 0.90;
                    if hex > 0.02 {
                        continue;
                    }
                    let inside = (-hex / 0.05).clamp(0.0, 1.0);
                    let grad = ((fx - fy) * 0.5 + 1.0) * 0.5;
                    let mut col = mix(OBSIDIAN, (17.0, 24.0, 38.0), grad * 0.7);
                    // Dual-tone rim.
                    if hex > -0.075 {
                        let rim_t = ((hex + 0.075) / 0.075).clamp(0.0, 1.0);
                        let rim = mix(ORANGE, CYAN, grad);
                        col = mix(col, rim, rim_t);
                    }
                    // R glyph (left) and X glyph (right).
                    let dr = [
                        segment_distance(fx, fy, -0.52, 0.35, -0.52, -0.35),
                        segment_distance(fx, fy, -0.52, -0.35, -0.16, -0.35),
                        segment_distance(fx, fy, -0.16, -0.35, -0.16, 0.02),
                        segment_distance(fx, fy, -0.16, 0.02, -0.52, 0.02),
                        segment_distance(fx, fy, -0.30, 0.02, -0.08, 0.35),
                    ]
                    .into_iter()
                    .fold(f32::INFINITY, f32::min);
                    let dx = segment_distance(fx, fy, 0.10, -0.35, 0.54, 0.35)
                        .min(segment_distance(fx, fy, 0.54, -0.35, 0.10, 0.35));
                    let mut glyph = (0.0f32, 0.0f32, 0.0f32);
                    let mut glyph_a = 0.0f32;
                    if dr < 0.085 {
                        glyph = mix(glyph, ORANGE, 1.0);
                        glyph_a = glyph_a.max((1.0 - dr / 0.085).clamp(0.0, 1.0));
                    }
                    if dx < 0.085 {
                        glyph = mix(glyph, CYAN, 1.0);
                        glyph_a = glyph_a.max((1.0 - dx / 0.085).clamp(0.0, 1.0));
                    }
                    if glyph_a > 0.0 {
                        col = mix(col, glyph, glyph_a);
                    }
                    acc_r += col.0;
                    acc_g += col.1;
                    acc_b += col.2;
                    acc_a += inside;
                }
            }
            let n = (samples * samples) as f32;
            let idx = (y * size + x) * 4;
            rgba[idx] = (acc_r / n).clamp(0.0, 255.0) as u8;
            rgba[idx + 1] = (acc_g / n).clamp(0.0, 255.0) as u8;
            rgba[idx + 2] = (acc_b / n).clamp(0.0, 255.0) as u8;
            rgba[idx + 3] = (acc_a / n * 255.0).clamp(0.0, 255.0) as u8;
        }
    }
    rgba
}

/// Encode one BMP/DIB icon image (bottom-up BGRA plus the 1bpp AND mask).
fn ico_image(size: usize, rgba: &[u8]) -> Vec<u8> {
    let mask_stride = size.div_ceil(32) * 4;
    let xor_size = size * size * 4;
    let and_size = mask_stride * size;
    let mut out = Vec::with_capacity(40 + xor_size + and_size);
    out.extend_from_slice(&40u32.to_le_bytes());
    out.extend_from_slice(&(size as i32).to_le_bytes());
    out.extend_from_slice(&((size as i32) * 2).to_le_bytes());
    out.extend_from_slice(&1u16.to_le_bytes());
    out.extend_from_slice(&32u16.to_le_bytes());
    out.extend_from_slice(&0u32.to_le_bytes());
    out.extend_from_slice(&((xor_size + and_size) as u32).to_le_bytes());
    out.extend_from_slice(&[0u8; 16]);
    for y in (0..size).rev() {
        for x in 0..size {
            let i = (y * size + x) * 4;
            out.push(rgba[i + 2]);
            out.push(rgba[i + 1]);
            out.push(rgba[i]);
            out.push(rgba[i + 3]);
        }
    }
    // AND mask: transparent pixels are 1. We use alpha 0 as transparent.
    for y in (0..size).rev() {
        let mut bits = vec![0u8; mask_stride];
        for x in 0..size {
            let a = rgba[(y * size + x) * 4 + 3];
            if a < 16 {
                bits[x / 8] |= 0x80 >> (x % 8);
            }
        }
        out.extend_from_slice(&bits);
    }
    out
}

fn build_ico(rgba_sizes: &[(usize, Vec<u8>)]) -> Vec<u8> {
    let mut out = Vec::new();
    out.extend_from_slice(&[0, 0, 1, 0]);
    out.extend_from_slice(&(rgba_sizes.len() as u16).to_le_bytes());
    let mut offset = 6 + 16 * rgba_sizes.len() as u32;
    let mut images = Vec::new();
    for (size, rgba) in rgba_sizes {
        let image = ico_image(*size, rgba);
        out.push(if *size >= 256 { 0 } else { *size as u8 });
        out.push(if *size >= 256 { 0 } else { *size as u8 });
        out.push(0);
        out.push(0);
        out.extend_from_slice(&1u16.to_le_bytes());
        out.extend_from_slice(&32u16.to_le_bytes());
        out.extend_from_slice(&(image.len() as u32).to_le_bytes());
        out.extend_from_slice(&offset.to_le_bytes());
        offset += image.len() as u32;
        images.push(image);
    }
    for image in images {
        out.extend_from_slice(&image);
    }
    out
}

fn main() {
    println!("cargo:rerun-if-changed=build.rs");
    let out_dir = PathBuf::from(env::var("OUT_DIR").expect("OUT_DIR"));
    let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR"));
    let assets = manifest.join("assets");
    let _ = fs::create_dir_all(&assets);

    let sizes = [16usize, 24, 32, 48, 64, 128, 256];
    let rendered: Vec<(usize, Vec<u8>)> = sizes
        .iter()
        .map(|&s| (s, render_emblem(s)))
        .collect();
    let ico = build_ico(&rendered);
    let _ = fs::write(assets.join("runex.ico"), &ico);
    let _ = fs::write(out_dir.join("runex.ico"), &ico);

    let target_os = env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    let target_env = env::var("CARGO_CFG_TARGET_ENV").unwrap_or_default();
    // Only the GNU linker understands the COFF resource object produced by
    // windres. MSVC builds still get the runtime window icon from logo.rs.
    if target_os == "windows" && target_env == "gnu" {
        let rc_path = out_dir.join("runex.rc");
        let obj_path = out_dir.join("runex_res.o");
        let _ = fs::write(&rc_path, "1 ICON \"runex.ico\"\n");
        if let Ok(status) = Command::new("windres")
            .current_dir(&out_dir)
            .args(["-O", "coff", "-i", "runex.rc", "-o", "runex_res.o"])
            .status()
        {
            if status.success() && obj_path.exists() {
                println!("cargo:rustc-link-arg={}", obj_path.display());
            }
        }
    }
}
