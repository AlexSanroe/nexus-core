# NEXUS 1.0.0 CLI, Debugger, LSP & Studio IDE Guide

```powershell
nexus run app.nxd                              # Run with 3-tier native JIT & Inline Caching
nexus build app.nxd -o app.exe                 # Bundle into 100% isolated standalone .exe
nexus test                                     # Run all 35/35 verification suites
nexus profile app.nxd                          # Per-function native JIT tier & call profiler
nexus debug app.nxd                            # Interactive step-through debugger (b, s, c, bt, g, p)
nexus fmt app.nxd                              # Format source file
nexus check app.nxd                            # Syntax & bytecode verification with source carets
nexus lsp                                      # Start JSON-RPC 2.0 LSP server (VS Code / Neovim)
nexus bindgen hdr.h lib.dll out.nxd            # Auto-generate C-FFI bindings
nexus pkg publish | search | install | verify  # Versioned SHA-256 package registry
nexus studio                                   # Launch Obsidian Black + Blaze Orange + White IDE
nexus repl                                     # Interactive REPL
```