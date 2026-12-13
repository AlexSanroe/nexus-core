//! Standalone `runex-lsp` Language Server binary (stdio JSON-RPC 2.0).

use runex_studio::lsp::{parse_json, read_message, write_message, LspServer};
use std::env;
use std::io::{self, BufReader};

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    if let Some(first) = args.first().map(String::as_str) {
        if matches!(first, "--version" | "-V" | "version") {
            println!("runex-lsp {} (Compact RUNEX Language Server)", env!("CARGO_PKG_VERSION"));
            return;
        }
        if matches!(first, "--help" | "-h" | "help") {
            println!("runex-lsp {} - stdio JSON-RPC 2.0 Language Server for .rx files", env!("CARGO_PKG_VERSION"));
            return;
        }
    }

    let stdin = io::stdin();
    let stdout = io::stdout();
    let mut reader = BufReader::new(stdin.lock());
    let mut writer = stdout.lock();
    let mut server = LspServer::new();

    while let Some(raw) = read_message(&mut reader) {
        if let Some(msg) = parse_json(&raw) {
            let (outgoing, should_exit) = server.handle_message(&msg);
            for out in outgoing {
                if write_message(&mut writer, &out.to_json()).is_err() {
                    return;
                }
            }
            if should_exit {
                break;
            }
        }
    }
}