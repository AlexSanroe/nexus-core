// NEXUS Language Server Protocol (LSP) -- Zero-Dependency Node.js Diagnostics & Completions
const { execFile } = require("child_process");
const { fileURLToPath } = require("url");

const KEYWORDS = [
  "fn", "let", "mut", "struct", "enum", "impl", "const", "extern", "import",
  "if", "else", "while", "for", "in", "match", "return", "break", "continue",
  "defer", "unsafe", "as", "sizeof", "true", "false", "null", "self",
  "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "isize", "usize",
  "f32", "f64", "bool", "void", "ptr", "slice",
  "Str", "StrBuilder", "Vec", "IntMap", "StrMap", "Option", "Result", "Arena", "JsonPool", "Executor"
];

let buf = Buffer.alloc(0);

function send(obj) {
  const body = Buffer.from(JSON.stringify(obj), "utf8");
  process.stdout.write(`Content-Length: ${body.length}\r\n\r\n`);
  process.stdout.write(body);
}

function checkUri(uri) {
  let fsPath;
  try { fsPath = fileURLToPath(uri); } catch { return; }
  execFile("nexusc", ["--check", fsPath], { timeout: 5000 }, (err, _out, stderr) => {
    const diags = [];
    if (err && stderr) {
      const lines = stderr.split(/\r?\n/);
      for (const ln of lines) {
        const m = ln.match(/^(.+):(\d+):(\d+):\s*error:\s*(.+)$/);
        if (m) {
          const line = Math.max(0, parseInt(m[2], 10) - 1);
          const col = Math.max(0, parseInt(m[3], 10) - 1);
          diags.push({
            range: { start: { line, character: col }, end: { line, character: col + 1 } },
            severity: 1,
            source: "nexusc",
            message: m[4]
          });
        }
      }
    }
    send({ jsonrpc: "2.0", method: "textDocument/publishDiagnostics", params: { uri, diagnostics: diags } });
  });
}

function handleMsg(msg) {
  if (msg.method === "initialize") {
    send({
      jsonrpc: "2.0",
      id: msg.id,
      result: {
        capabilities: {
          textDocumentSync: 1,
          completionProvider: { triggerCharacters: [".", ":"] }
        },
        serverInfo: { name: "nexus-lsp", version: "1.2.0" }
      }
    });
  } else if (msg.method === "shutdown") {
    send({ jsonrpc: "2.0", id: msg.id, result: null });
  } else if (msg.method === "exit") {
    process.exit(0);
  } else if (msg.method === "textDocument/didOpen" || msg.method === "textDocument/didSave") {
    if (msg.params && msg.params.textDocument) checkUri(msg.params.textDocument.uri);
  } else if (msg.method === "textDocument/completion") {
    send({
      jsonrpc: "2.0",
      id: msg.id,
      result: KEYWORDS.map(k => ({ label: k, kind: 14 }))
    });
  }
}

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
    const raw = buf.slice(idx + 4, idx + 4 + len).toString("utf8");
    buf = buf.slice(idx + 4 + len);
    try { handleMsg(JSON.parse(raw)); } catch {}
  }
});