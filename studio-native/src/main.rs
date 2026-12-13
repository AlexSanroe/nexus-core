//! RUNEX Studio — native Rust++ (Rust + NEXUS) desktop IDE.
//!
//! The binary is deliberately tiny: it opens a GPU-backed eframe viewport and
//! hands control to [`runex_studio::app::StudioApp`]. All IDE behaviour lives
//! in the library so it can be unit-tested without a window.

#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

use std::sync::Arc;

use runex_studio::app::StudioApp;
use runex_studio::logo;

fn main() -> eframe::Result<()> {
    runex_studio::updater::cleanup_old_binaries();
    let _ = runex_studio::updater::activate_bundled_toolchain();
    let viewport = eframe::egui::ViewportBuilder::default()
        .with_title("RUNEX Studio")
        .with_inner_size([1440.0, 900.0])
        .with_min_inner_size([980.0, 600.0])
        .with_icon(Arc::new(logo::app_icon()));

    let options = eframe::NativeOptions {
        viewport,
        ..Default::default()
    };

    eframe::run_native(
        "RUNEX Studio",
        options,
        Box::new(|cc| Ok(Box::new(StudioApp::new(cc)))),
    )
}
