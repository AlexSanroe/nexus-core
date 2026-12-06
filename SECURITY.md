# Security Policy

## Reporting a Vulnerability
Please open a GitHub Security Advisory (private report) before disclosing security vulnerabilities publicly.

## Production Deployment Guidelines
- **SQL Queries:** Always use parameterized `?` bindings (`sql_exec(db, "SELECT * FROM users WHERE name = ?", [input])`) for untrusted user input. Never concatenate untrusted input into SQL strings.
- **Public HTTP Servers:** `http_serve_async` enforces header/body caps (16 KB headers / 1 MB body) and 15-second idle timeouts, and is designed to sit behind a TLS-terminating reverse proxy (Nginx, Caddy, or Cloudflare) when exposed to the public internet.
- **Cryptography:** The embedded ChaCha20+HMAC-SHA256 AEAD (`crypto_encrypt`/`crypto_decrypt`) and HS256 JWT modules are zero-dependency reference implementations and have not undergone a formal third-party cryptographic audit. For regulated financial or compliance workloads, bind OpenSSL or libsodium via `nexus bindgen`.
- **Sandboxing:** NEXUS scripts have full access to the host filesystem, environment, network, and FFI (`ffi_open_lib`). Do not execute untrusted `.nxd` code without OS-level sandboxing.