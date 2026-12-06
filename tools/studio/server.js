const http = require("http");
const fs = require("fs");
const path = require("path");
const { execFile } = require("child_process");

const PORT = parseInt(process.env.NEXUS_PORT || "7788", 10);
const ROOT = process.cwd();
const STUDIO_DIR = __dirname;

function findBin(name) {
  const cands = [
    path.join(ROOT, "build", name),
    path.join(ROOT, "bin", name),
    path.join(process.env.USERPROFILE || "", ".nexus", "bin", name),
    name
  ];
  for (const c of cands) { if (fs.existsSync(c)) return c; }
  return name;
}

const NEXUSC = findBin("nexusc.exe");
const NEXUS_DYN = findBin("nexus-dyn.exe");
const NEXUS_CLI = findBin("nexus.exe");

const TEMPLATES = [
  { id: "v16-showcase", name: "v16 Concurrency + OOP + Match", ext: ".nxd", code: "// NEXUS v26.0.0 -- String Interpolation, Inheritance, Match & Multi-Core Spawn\nclass Shape {\n    fn init(name) { this.name = name }\n    fn label() { return \"Shape(${this.name})\" }\n}\nclass Circle < Shape {\n    fn init(r) { super.init(\"Circle\"); this.r = r }\n    fn area() { return 3.14159 * this.r * this.r }\n    fn label() { return \"${super.label()} r=${this.r} area=${this.area()}\" }\n}\n\nfn count_primes(lim) {\n    c = 0; n = 2\n    while n <= lim {\n        ok = 1; d = 2\n        while d * d <= n { if n % d == 0 { ok = 0; break }; d += 1 }\n        c += ok; n += 1\n    }\n    return c\n}\n\nc = Circle(10)\nprint(c.label())\n\nstatus = match 200 {\n    200, 201 => \"OK\"\n    404 => \"NOT_FOUND\"\n    _ => \"ERROR\"\n}\nprint(\"HTTP Status: ${status}\")\n\nt1 = spawn(count_primes, 100000)\nt2 = spawn(count_primes, 100000)\nprint(\"Parallel 2-core primes: ${await(t1)} + ${await(t2)}\")\njit_stats()\ngc_stats()\n" },
  { id: "ai-tensor", name: "8-Core Tensor & Neural Net", ext: ".nxd", code: "// Multi-Core Tensor MatMul + Backprop Neural Net\nN = 256\na = tensor_new(N * N, 1.5); b = tensor_new(N * N, 2.0)\nt0 = time_ms(); c = tensor_matmul(a, b, N, N, N); t1 = time_ms()\nprint(\"Parallel ${N}x${N} MatMul (${cpu_cores()} cores): ${t1 - t0} ms | c[0]=${c[0]}\")\n\nX = [[0,0],[0,1],[1,0],[1,1]]; Y = [[0],[1],[1],[0]]\nmodel = ai_train_mlp(X, Y, 6, 3000, 0.5)\nprint(\"XOR Neural Net trained! loss=${model.loss} pred(1,0)=${ai_predict_mlp(model, [1,0])[0]}\")\ngc_stats()\n" },
  { id: "rest-api", name: "Live Concurrent JSON REST API", ext: ".nxd", code: "// Multi-Threaded JSON API + Persistent Disk DB\ndb = db_new()\ndb_insert(db, { id: 1, title: \"Deploy NEXUS v16\", status: \"active\" })\ndb_save(db, \"build/studio_tasks.nxdb\")\nprint(\"Saved JSON DB: ${json_stringify(db)}\")\ngc_stats()\n" },
  { id: "graphics-3d", name: "3D Z-Buffer Rasterizer", ext: ".nxd", code: "// Real-Time Software 3D Cube Renderer\ngfx_init(420, 280)\ngfx_clear(9, 9, 11)\ngfx_cube(0.65, 0.45, 3.6)\ngfx_save(\"build/studio_3d.bmp\")\nprint(\"Rendered 420x280 3D cube with Z-buffer!\")\ngc_stats()\n" },
  { id: "web-app", name: "Interactive Web App Export", ext: ".nxd", code: "// Export Interactive HTML Dashboard\nhtml = \"<h1 style='color:#ff5500'>NEXUS v16 Live App</h1><div class='card' style='background:#111;border:1px solid #333'><p>Generated natively from NEXUS v26.0.0</p><button style='background:#ff5500;color:#fff' onclick=\\\"alert('NEXUS v16 Active!')\\\">Trigger Action</button></div>\"\nweb_save(\"build/studio_web.html\", \"NEXUS v16 Web App\", html)\nprint(\"Generated Live Web Preview!\")\n" },
  { id: "regex-bin", name: "Regex & Binary PE Inspector", ext: ".nxd", code: "// Native Regex + Binary Buffer Inspector\nver = regex_find(\"v\\\\d+\\\\.\\\\d+\\\\.\\\\d+\", \"NEXUS v26.0.0 Production\")\nbin = bytes_read_file(\"build/nexus.exe\")\nprint(\"Regex extracted: ${ver} | nexus.exe size=${len(bin)} bytes | MZ=${bin[0]},${bin[1]}\")\n" },
  { id: "sys-native", name: "Systems Static (.nx) Win64/Linux", ext: ".nx", code: "// NEXUS Systems Static Tier (compiles to 7 native targets)\nimport \"std/simple\"\nfn main() -> i32 {\n    show(\"NEXUS v16 Systems Compiler: Zero-GCC Native Binary!\")\n    return 0\n}\n" }
];

function listFiles(dir, prefix = "") {
  const out = [];
  if (!fs.existsSync(dir)) return out;
  for (const ent of fs.readdirSync(dir, { withFileTypes: true })) {
    if (ent.name.startsWith(".") || ent.name === "build" || ent.name === "dist" || ent.name === "node_modules") continue;
    const rel = prefix ? prefix + "/" + ent.name : ent.name;
    if (ent.isDirectory()) {
      out.push(...listFiles(path.join(dir, ent.name), rel));
    } else if (/\.(nxd|nx|nxs|toml|md|c|h)$/.test(ent.name)) {
      out.push(rel);
    }
  }
  return out;
}

function sendJson(res, code, obj) {
  const body = JSON.stringify(obj);
  res.writeHead(code, { "Content-Type": "application/json", "Content-Length": Buffer.byteLength(body) });
  res.end(body);
}

function execCapture(bin, args, cwd) {
  return new Promise(resolve => {
    const t0 = Date.now();
    execFile(bin, args, { cwd, maxBuffer: 8 * 1024 * 1024 }, (err, stdout, stderr) => {
      const output = (stdout || "") + (stderr ? (stdout ? "\n" : "") + stderr : "");
      const code = err && typeof err.code === "number" ? err.code : (err ? 1 : 0);
      const gcM = output.match(/\[GC\]\s+live=(\d+)\s+collections=(\d+)\s+freed=(\d+)/);
      const jitM = output.match(/\[JIT\]\s+compiled_fns=(\d+)\s+code_bytes=(\d+)/);
      const prevM = output.match(/PREVIEW:([^\r\n]+)/);
      resolve({
        ok: code === 0,
        code,
        ms: Date.now() - t0,
        output,
        gc: gcM ? { live: +gcM[1], collections: +gcM[2], freed: +gcM[3] } : null,
        jit: jitM ? { fns: +jitM[1], bytes: +jitM[2] } : null,
        preview: prevM ? prevM[1].trim() : null
      });
    });
  });
}

const server = http.createServer((req, res) => {
  const u = new URL(req.url, "http://127.0.0.1");
  const p = u.pathname;

  if (req.method === "GET" && p === "/") {
    const html = fs.readFileSync(path.join(STUDIO_DIR, "index.html"), "utf8");
    res.writeHead(200, { "Content-Type": "text/html; charset=utf-8" });
    return res.end(html);
  }
  if (req.method === "GET" && p === "/api/info") {
    const stdDir = path.join(ROOT, "std");
    const stdlib = fs.existsSync(stdDir) ? fs.readdirSync(stdDir).filter(f => f.endsWith(".nx")) : [];
    return sendJson(res, 200, { version: "1.0.0", root: ROOT, stdlib, templates: TEMPLATES });
  }
  if (req.method === "GET" && p === "/api/files") {
    return sendJson(res, 200, { files: listFiles(ROOT) });
  }
  if (req.method === "GET" && p === "/api/search") {
    const q = (u.searchParams.get("q") || "").trim().toLowerCase();
    const hits = [];
    if (q.length >= 2) {
      for (const rel of listFiles(ROOT)) {
        const full = path.join(ROOT, rel);
        try {
          const lines = fs.readFileSync(full, "utf8").split(/\r?\n/);
          for (let i = 0; i < lines.length && hits.length < 80; i++) {
            if (lines[i].toLowerCase().includes(q)) hits.push({ path: rel, line: i + 1, text: lines[i].trim().slice(0, 120) });
          }
        } catch {}
      }
    }
    return sendJson(res, 200, { hits });
  }
  if (req.method === "GET" && p === "/api/file") {
    const rel = u.searchParams.get("path") || "";
    const full = path.resolve(ROOT, rel);
    if (!full.startsWith(ROOT) || !fs.existsSync(full)) return sendJson(res, 404, { error: "Not found" });
    return sendJson(res, 200, { path: rel, content: fs.readFileSync(full, "utf8") });
  }
  if (req.method === "GET" && p === "/preview") {
    const rel = u.searchParams.get("path") || "";
    const full = path.resolve(ROOT, rel);
    if (!full.startsWith(ROOT) || !fs.existsSync(full)) { res.writeHead(404); return res.end("Not found"); }
    const ct = rel.endsWith(".bmp") ? "image/bmp" : rel.endsWith(".png") ? "image/png" : "text/html; charset=utf-8";
    res.writeHead(200, { "Content-Type": ct });
    return fs.createReadStream(full).pipe(res);
  }

  let body = "";
  req.on("data", c => body += c);
  req.on("end", async () => {
    let data = {};
    try { data = body ? JSON.parse(body) : {}; } catch {}

    if (req.method === "POST" && p === "/api/repl") {
      const code = String(data.code || "");
      const tmp = path.join(ROOT, "build", "_studio_repl.nxd");
      fs.mkdirSync(path.dirname(tmp), { recursive: true });
      fs.writeFileSync(tmp, code.includes("print(") ? code : `print(${code})\n`, "utf8");
      const r = await execCapture(NEXUS_DYN, [tmp], ROOT);
      return sendJson(res, 200, r);
    }

    if (req.method === "POST" && p === "/api/bench") {
      const b1 = await execCapture(NEXUS_DYN, [path.join(ROOT, "examples", "v12_bench.nxd")], ROOT);
      const b2 = await execCapture(NEXUS_DYN, [path.join(ROOT, "examples", "v15_production_test.nxd")], ROOT);
      const b3 = await execCapture(NEXUS_DYN, [path.join(ROOT, "examples", "v17_complete_test.nxd")], ROOT);
      return sendJson(res, 200, { ok: b1.ok && b2.ok && b3.ok, output: [b1.output, b2.output, b3.output].join("\n---\n") });
    }

    if (req.method === "POST" && p === "/api/fmt") {
      const rel = data.path || "workspace/untitled.nxd";
      const full = path.resolve(ROOT, rel);
      if (!full.startsWith(ROOT)) return sendJson(res, 400, { error: "Invalid path" });
      fs.mkdirSync(path.dirname(full), { recursive: true });
      fs.writeFileSync(full, data.content ?? "", "utf8");
      const r = await execCapture(NEXUS_CLI, ["fmt", full], ROOT);
      return sendJson(res, 200, { ...r, content: fs.readFileSync(full, "utf8") });
    }

    if (req.method === "POST" && p === "/api/debug") {
      const rel = data.path || "workspace/untitled.nxd";
      const full = path.resolve(ROOT, rel);
      if (!full.startsWith(ROOT)) return sendJson(res, 400, { error: "Invalid path" });
      if (typeof data.content === "string") { fs.mkdirSync(path.dirname(full), { recursive: true }); fs.writeFileSync(full, data.content, "utf8"); }
      const bps = (Array.isArray(data.breakpoints) && data.breakpoints.length) ? data.breakpoints.join(",") : "1";
      const r = await execCapture(NEXUS_DYN, ["--bp", bps, full], ROOT);
      return sendJson(res, 200, r);
    }

    if (req.method === "POST" && p === "/api/profile") {
      const rel = data.path || "workspace/untitled.nxd";
      const full = path.resolve(ROOT, rel);
      if (!full.startsWith(ROOT)) return sendJson(res, 400, { error: "Invalid path" });
      if (typeof data.content === "string") { fs.mkdirSync(path.dirname(full), { recursive: true }); fs.writeFileSync(full, data.content, "utf8"); }
      const r = await execCapture(NEXUS_DYN, ["--profile", full], ROOT);
      const rows = [];
      for (const line of r.output.split(/\r?\n/)) {
        const m = line.match(/\[PROFILE\]\s+fn=(\S+)\s+tier=(\S+)\s+calls=(\d+)\s+bc_bytes=(\d+)/);
        if (m) rows.push({ fn: m[1], tier: m[2], calls: +m[3], bc: +m[4] });
      }
      return sendJson(res, 200, { ...r, profile: rows });
    }

    if (req.method === "POST" && p === "/api/check") {
      const rel = data.path || "workspace/untitled.nxd";
      const full = path.resolve(ROOT, rel);
      if (!full.startsWith(ROOT)) return sendJson(res, 400, { error: "Invalid path" });
      fs.mkdirSync(path.dirname(full), { recursive: true });
      fs.writeFileSync(full, data.content ?? "", "utf8");
      const r = await execCapture(NEXUS_CLI, ["check", full], ROOT);
      return sendJson(res, 200, r);
    }

    if (req.method === "POST" && p === "/api/save") {
      const rel = data.path || "workspace/untitled.nxd";
      const full = path.resolve(ROOT, rel);
      if (!full.startsWith(ROOT)) return sendJson(res, 400, { error: "Invalid path" });
      fs.mkdirSync(path.dirname(full), { recursive: true });
      fs.writeFileSync(full, data.content ?? "", "utf8");
      return sendJson(res, 200, { ok: true, path: rel });
    }

    if (req.method === "POST" && p === "/api/run") {
      const action = data.action || "run";
      const rel = data.path || "workspace/scratch.nxd";
      const full = path.resolve(ROOT, rel);
      if (typeof data.content === "string") {
        fs.mkdirSync(path.dirname(full), { recursive: true });
        fs.writeFileSync(full, data.content, "utf8");
      }
      const ext = path.extname(full).toLowerCase();
      const base = path.basename(full, ext);

      if (action === "test") {
        const r = await execCapture(NEXUS_CLI, ["test"], ROOT);
        return sendJson(res, 200, r);
      }
      if (ext === ".nxd") {
        if (action === "export-exe") {
          const relOut = path.join("build", base + "_standalone.exe");
          const absOut = path.join(ROOT, relOut);
          const r = await execCapture(NEXUS_CLI, ["build", full, "-o", absOut], ROOT);
          return sendJson(res, 200, { ...r, artifact: relOut });
        }
        const r = await execCapture(NEXUS_DYN, [full], ROOT);
        return sendJson(res, 200, r);
      } else {
        if (action === "run") {
          const r = await execCapture(NEXUSC, ["run", full], ROOT);
          return sendJson(res, 200, r);
        }
        const outExt = action === "wasm" ? ".html" : action === "llvm" ? ".ll" : action === "freestanding" ? ".o" : action.includes("linux") || action === "arm64" ? ".elf" : ".exe";
        const relOut = path.join("build", base + "_" + action + outExt);
        const args = action === "freestanding" ? ["build", full, "--freestanding", "-o", path.join(ROOT, relOut)] : ["build", full, "--target", action, "-o", path.join(ROOT, relOut)];
        const r = await execCapture(NEXUSC, args, ROOT);
        return sendJson(res, 200, { ...r, artifact: relOut });
      }
    }

    sendJson(res, 404, { error: "Unknown route" });
  });
});

server.listen(PORT, "127.0.0.1", () => {
  console.log(`NEXUS Studio Ultimate v26.0.0 running at http://127.0.0.1:${PORT}`);
});