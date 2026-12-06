#!/usr/bin/env node
// NEXUS v25.0.0 Language Server Protocol (LSP 3.17, JSON-RPC 2.0 over stdio)
// Works with VS Code, Neovim, Helix, Zed, Sublime & NEXUS Studio
const fs = require("fs");
const path = require("path");
const os = require("os");
const { execFile } = require("child_process");

const BUILTINS = [
  ["print", "print(val...) -> nil", "Print values to stdout"],
  ["assert", "assert(cond, msg) -> nil", "Throw assertion failure if cond is falsy"],
  ["len", "len(x) -> num", "Length of string, list, map, bytes, or tensor"],
  ["spawn", "spawn(fn, args...) -> Task", "Lock-free multi-core native JIT/VM thread spawn"],
  ["await", "await(task) -> val", "Wait for spawned task result"],
  ["chan_new", "chan_new(cap) -> Chan", "Create bounded thread-safe channel"],
  ["tensor_new", "tensor_new(n, fill) -> Tensor", "Allocate packed Float64 tensor for SSE2/AVX2"],
  ["tensor_dot", "tensor_dot(a, b) -> num", "256-bit AVX2 + FMA dot product"],
  ["tensor_matmul", "tensor_matmul(a, b, m, k, n) -> Tensor", "8-core L1-tiled AVX2+FMA matrix multiplication"],
  ["sql_open", "sql_open(path) -> DB", "Open embedded relational SQL database"],
  ["sql_exec", "sql_exec(db, query) -> list|num", "Execute SQL (JOIN, INDEX, GROUP BY, BEGIN/ROLLBACK)"],
  ["sql_save", "sql_save(db, path) -> bool", "Persist SQL tables cleanly to disk"],
  ["wal_open", "wal_open(base) -> handle", "Open crash-safe CRC-32 Write-Ahead Log store"],
  ["wal_set", "wal_set(w, key, val) -> bool", "Write durable key/value frame with CRC-32 + fsync"],
  ["wal_get", "wal_get(w, key, def?) -> val", "Read value from WAL store or active TX"],
  ["wal_begin", "wal_begin(w) -> bool", "Begin atomic WAL transaction"],
  ["wal_commit", "wal_commit(w) -> bool", "Commit atomic WAL transaction"],
  ["wal_rollback", "wal_rollback(w) -> bool", "Rollback active WAL transaction"],
  ["wal_checkpoint", "wal_checkpoint(w) -> bool", "Atomically compact WAL into snapshot"],
  ["http_serve_async", "http_serve_async(port, max, fn) -> num", "Non-blocking multiplexed HTTP/1.1 Keep-Alive server"],
  ["http_get", "http_get(url) -> str", "HTTPS/TLS 1.3 GET client"],
  ["ws_serve", "ws_serve(port, max, fn) -> num", "RFC-6455 WebSocket server"],
  ["tcp_connect", "tcp_connect(host, port) -> handle", "Raw TCP client socket"],
  ["crypto_encrypt", "crypto_encrypt(key, plain) -> hex", "RFC-8439 ChaCha20 + HMAC-SHA256 AEAD encrypt"],
  ["crypto_decrypt", "crypto_decrypt(key, hex) -> str|nil", "Authenticated ChaCha20+HMAC decrypt"],
  ["jwt_sign", "jwt_sign(payload, secret) -> str", "Sign HS256 JWT token"],
  ["jwt_verify", "jwt_verify(token, secret) -> map|nil", "Verify HS256 JWT token"],
  ["uuid_v4", "uuid_v4() -> str", "OS CSPRNG RFC-4122 UUID v4"],
  ["compress_str", "compress_str(s) -> str", "Zero-dependency LZSS compression"],
  ["decompress_str", "decompress_str(s) -> str|nil", "Bounds-checked LZSS decompression"],
  ["utf8_len", "utf8_len(s) -> num", "RFC-3629 Unicode codepoint count"],
  ["utf8_slice", "utf8_slice(s, a, b) -> str", "Codepoint-safe UTF-8 slice"],
  ["module_load", "module_load(path) -> map", "Load isolated cached module namespace"],
  ["win_open", "win_open(w, h, title, headless?) -> id", "Open native Win32 32-bit framebuffer window"],
  ["win_rect", "win_rect(id, x, y, w, h, rgb) -> bool", "Draw filled rectangle to framebuffer"],
  ["win_circle", "win_circle(id, cx, cy, r, rgb) -> bool", "Draw filled circle to framebuffer"],
  ["win_present", "win_present(id) -> bool", "Blit framebuffer to OS window"],
  ["win_save_bmp", "win_save_bmp(id, path) -> bool", "Export lossless 32-bit BMP"],
  ["gpu_export_webgpu", "gpu_export_webgpu(path, title, wgsl) -> bool", "Generate WebGPU WGSL HTML5 app"],
  ["arch_info", "arch_info() -> map", "Host OS, architecture, AVX2, and ARM64 JIT info"],
  ["ic_stats", "ic_stats() -> num", "Print and return Inline Cache hit rate (%)"],
  ["jit_stats", "jit_stats() -> num", "Print and return compiled native JIT function count"]
];
const KEYWORDS = ["fn", "class", "extends", "import", "as", "global", "match", "if", "else", "while", "for", "in", "return", "break", "continue", "try", "catch", "throw", "this", "super", "true", "false", "nil", "and", "or"];

const docs = new Map();
function findNexusDyn() {
  const cands = [
    path.join(process.cwd(), "build", process.platform === "win32" ? "nexus-dyn.exe" : "nexus-dyn"),
    path.join(os.homedir(), ".nexus", "bin", process.platform === "win32" ? "nexus-dyn.exe" : "nexus-dyn"),
    process.platform === "win32" ? "nexus-dyn.exe" : "nexus-dyn"
  ];
  for (const c of cands) { if (fs.existsSync(c)) return c; }
  return cands[2];
}
const NEXUS_DYN = findNexusDyn();

function uriToPath(uri) {
  if (!uri || !uri.startsWith("file://")) return uri || "";
  let p = decodeURIComponent(uri.replace(/^file:\/\//, ""));
  if (process.platform === "win32" && /^\/[A-Za-z]:/.test(p)) p = p.slice(1);
  return p;
}

function extractSymbols(text) {
  const syms = [];
  const lines = text.split(/\r?\n/);
  for (let i = 0; i < lines.length; i++) {
    const ln = lines[i];
    let m;
    if ((m = ln.match(/^\s*(?:fn|def)\s+([A-Za-z_]\w*)\s*\(([^)]*)\)/))) {
      syms.push({ name: m[1], kind: 12, detail: `fn ${m[1]}(${m[2].trim()})`, line: i, col: ln.indexOf(m[1]) });
    } else if ((m = ln.match(/^\s*class\s+([A-Za-z_]\w*)/))) {
      syms.push({ name: m[1], kind: 5, detail: `class ${m[1]}`, line: i, col: ln.indexOf(m[1]) });
    } else if ((m = ln.match(/^\s*import\s+"([^"]+)"\s+as\s+([A-Za-z_]\w*)/))) {
      syms.push({ name: m[2], kind: 2, detail: `module ${m[2]} ("${m[1]}")`, line: i, col: ln.indexOf(m[2]) });
    }
  }
  return syms;
}

function wordAt(text, line, char) {
  const ln = (text.split(/\r?\n/)[line]) || "";
  let s = char, e = char;
  while (s > 0 && /[A-Za-z0-9_]/.test(ln[s - 1])) s--;
  while (e < ln.length && /[A-Za-z0-9_]/.test(ln[e])) e++;
  return ln.slice(s, e);
}

function sendMsg(obj) {
  const body = Buffer.from(JSON.stringify(obj), "utf8");
  process.stdout.write(`Content-Length: ${body.length}\r\n\r\n`);
  process.stdout.write(body);
}

function publishDiagnostics(uri, text) {
  const tmp = path.join(os.tmpdir(), `nexus_lsp_${process.pid}.nxd`);
  fs.writeFileSync(tmp, text, "utf8");
  execFile(NEXUS_DYN, ["--check", tmp], { timeout: 3000 }, (err, stdout, stderr) => {
    try { fs.unlinkSync(tmp); } catch {}
    const diags = [];
    const out = (stderr || "") + "\n" + (stdout || "");
    const re = /\[SYNTAX ERROR\]\s+line\s+(\d+)(?:,\s+col\s+(\d+))?:\s*([^\n]+)/g;
    let m;
    while ((m = re.exec(out)) !== null) {
      const ln = Math.max(0, parseInt(m[1], 10) - 1);
      const col = Math.max(0, parseInt(m[2] || "1", 10) - 1);
      diags.push({
        range: { start: { line: ln, character: col }, end: { line: ln, character: col + 8 } },
        severity: 1,
        source: "nexus-lsp",
        message: m[3].trim()
      });
    }
    sendMsg({ jsonrpc: "2.0", method: "textDocument/publishDiagnostics", params: { uri, diagnostics: diags } });
  });
}

function handleMsg(msg) {
  const { id, method, params } = msg;
  if (method === "initialize") {
    return sendMsg({
      jsonrpc: "2.0", id,
      result: {
        serverInfo: { name: "nexus-lsp", version: "25.0.0" },
        capabilities: {
          textDocumentSync: 1,
          completionProvider: { triggerCharacters: [".", "_"] },
          hoverProvider: true,
          definitionProvider: true,
          documentSymbolProvider: true
        }
      }
    });
  }
  if (method === "shutdown") return sendMsg({ jsonrpc: "2.0", id, result: null });
  if (method === "exit") process.exit(0);

  if (method === "textDocument/didOpen") {
    docs.set(params.textDocument.uri, params.textDocument.text);
    publishDiagnostics(params.textDocument.uri, params.textDocument.text);
    return;
  }
  if (method === "textDocument/didChange") {
    const text = params.contentChanges[params.contentChanges.length - 1].text;
    docs.set(params.textDocument.uri, text);
    publishDiagnostics(params.textDocument.uri, text);
    return;
  }
  if (method === "textDocument/completion") {
    const text = docs.get(params.textDocument.uri) || "";
    const items = [];
    for (const kw of KEYWORDS) items.push({ label: kw, kind: 14, detail: "keyword" });
    for (const [name, sig, doc] of BUILTINS) items.push({ label: name, kind: 3, detail: sig, documentation: doc });
    for (const s of extractSymbols(text)) items.push({ label: s.name, kind: s.kind === 5 ? 7 : 3, detail: s.detail });
    return sendMsg({ jsonrpc: "2.0", id, result: items });
  }
  if (method === "textDocument/hover") {
    const text = docs.get(params.textDocument.uri) || "";
    const w = wordAt(text, params.position.line, params.position.character);
    const bi = BUILTINS.find(b => b[0] === w);
    if (bi) return sendMsg({ jsonrpc: "2.0", id, result: { contents: { kind: "markdown", value: `\`\`\`nexus\n${bi[1]}\n\`\`\`\n${bi[2]}` } } });
    const sym = extractSymbols(text).find(s => s.name === w);
    if (sym) return sendMsg({ jsonrpc: "2.0", id, result: { contents: { kind: "markdown", value: `\`\`\`nexus\n${sym.detail}\n\`\`\`\nDefined at line ${sym.line + 1}` } } });
    return sendMsg({ jsonrpc: "2.0", id, result: null });
  }
  if (method === "textDocument/definition") {
    const text = docs.get(params.textDocument.uri) || "";
    const w = wordAt(text, params.position.line, params.position.character);
    const sym = extractSymbols(text).find(s => s.name === w);
    if (sym) {
      return sendMsg({
        jsonrpc: "2.0", id,
        result: { uri: params.textDocument.uri, range: { start: { line: sym.line, character: sym.col }, end: { line: sym.line, character: sym.col + sym.name.length } } }
      });
    }
    return sendMsg({ jsonrpc: "2.0", id, result: null });
  }
  if (method === "textDocument/documentSymbol") {
    const text = docs.get(params.textDocument.uri) || "";
    const syms = extractSymbols(text).map(s => ({
      name: s.name, detail: s.detail, kind: s.kind,
      range: { start: { line: s.line, character: 0 }, end: { line: s.line, character: 80 } },
      selectionRange: { start: { line: s.line, character: s.col }, end: { line: s.line, character: s.col + s.name.length } }
    }));
    return sendMsg({ jsonrpc: "2.0", id, result: syms });
  }
  if (id !== undefined) sendMsg({ jsonrpc: "2.0", id, result: null });
}

let buf = Buffer.alloc(0);
process.stdin.on("data", chunk => {
  buf = Buffer.concat([buf, chunk]);
  while (true) {
    const idx = buf.indexOf("\r\n\r\n");
    if (idx < 0) break;
    const hdr = buf.slice(0, idx).toString("ascii");
    const m = hdr.match(/Content-Length:\s*(\d+)/i);
    if (!m) { buf = buf.slice(idx + 4); continue; }
    const len = parseInt(m[1], 10);
    if (buf.length < idx + 4 + len) break;
    const body = buf.slice(idx + 4, idx + 4 + len).toString("utf8");
    buf = buf.slice(idx + 4 + len);
    try { handleMsg(JSON.parse(body)); } catch {}
  }
});