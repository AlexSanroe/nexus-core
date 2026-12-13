//! RUNEX Studio — native Rust++ (Rust + NEXUS) system IDE.
//!
//! The library exposes the whole engineering core so unit and integration
//! tests can exercise the transpiler, diagnostics, inspector, binary analysis,
//! editor helpers, and layout math without launching a window.

pub mod updater;
pub mod doctor;
pub mod dialogs;
pub mod app;
pub mod ast;
pub mod compiler;
pub mod fmt;
pub mod lsp;
pub mod project;
pub mod toolchain;
pub mod editor;
pub mod highlighter;
pub mod icons;
pub mod inspector;
pub mod logo;
pub mod rea;
pub mod runner;
pub mod templates;
pub mod theme;
pub mod transpiler;
pub mod widgets;
