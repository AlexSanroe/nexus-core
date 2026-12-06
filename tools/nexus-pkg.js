#!/usr/bin/env node
// NEXUS v25.0.0 Versioned Package Registry & Deterministic SHA-256 Lockfile (`nexus pkg <publish|search|install|verify>`)
const fs = require("fs");
const path = require("path");
const os = require("os");
const crypto = require("crypto");

const REG_ROOT = process.env.NEXUS_REGISTRY || path.join(os.homedir(), ".nexus", "registry");
const INDEX_PATH = path.join(REG_ROOT, "index.json");

function ensureReg() {
  fs.mkdirSync(path.join(REG_ROOT, "packages"), { recursive: true });
  if (!fs.existsSync(INDEX_PATH)) fs.writeFileSync(INDEX_PATH, JSON.stringify({ packages: {} }, null, 2));
}
function loadIndex() { ensureReg(); return JSON.parse(fs.readFileSync(INDEX_PATH, "utf8")); }
function saveIndex(idx) { fs.writeFileSync(INDEX_PATH, JSON.stringify(idx, null, 2)); }

function hashDir(dir) {
  const h = crypto.createHash("sha256");
  function walk(d, rel) {
    const entries = fs.readdirSync(d, { withFileTypes: true }).sort((a, b) => a.name.localeCompare(b.name));
    for (const e of entries) {
      if (e.name === "nexus.lock" || e.name === "nexus_modules") continue;
      const full = path.join(d, e.name), r = rel ? `${rel}/${e.name}` : e.name;
      if (e.isDirectory()) walk(full, r);
      else { h.update(r + "\0"); h.update(fs.readFileSync(full)); }
    }
  }
  walk(dir, "");
  return h.digest("hex");
}

function copyDir(src, dst) {
  fs.mkdirSync(dst, { recursive: true });
  for (const e of fs.readdirSync(src, { withFileTypes: true })) {
    if (e.name === "nexus_modules" || e.name === "nexus.lock") continue;
    const s = path.join(src, e.name), d = path.join(dst, e.name);
    if (e.isDirectory()) copyDir(s, d);
    else fs.copyFileSync(s, d);
  }
}

const [cmd, ...args] = process.argv.slice(2);
if (cmd === "publish") {
  const dir = path.resolve(args[0] || ".");
  const mf = path.join(dir, "nexus.json");
  if (!fs.existsSync(mf)) { console.error("[nexus pkg] Missing nexus.json in", dir); process.exit(1); }
  const meta = JSON.parse(fs.readFileSync(mf, "utf8"));
  if (!meta.name || !meta.version) { console.error("[nexus pkg] nexus.json requires name & version"); process.exit(1); }
  const idx = loadIndex();
  const dst = path.join(REG_ROOT, "packages", meta.name, meta.version);
  fs.rmSync(dst, { recursive: true, force: true });
  copyDir(dir, dst);
  const sha256 = hashDir(dst);
  idx.packages[meta.name] = idx.packages[meta.name] || { description: meta.description || "", versions: {} };
  idx.packages[meta.name].description = meta.description || idx.packages[meta.name].description;
  idx.packages[meta.name].versions[meta.version] = { sha256, publishedAt: new Date().toISOString() };
  saveIndex(idx);
  console.log(`[nexus pkg] Published ${meta.name}@${meta.version} (sha256=${sha256.slice(0, 16)}...)`);
} else if (cmd === "search") {
  const q = (args[0] || "").toLowerCase();
  const idx = loadIndex();
  const hits = Object.entries(idx.packages).filter(([n, p]) => !q || n.toLowerCase().includes(q) || (p.description || "").toLowerCase().includes(q));
  for (const [n, p] of hits) {
    const vers = Object.keys(p.versions).sort();
    console.log(`  ${n}@${vers[vers.length - 1]} -- ${p.description || "(no description)"}`);
  }
  console.log(`[nexus pkg] ${hits.length} package(s) matched.`);
} else if (cmd === "install") {
  const spec = args[0];
  if (!spec) { console.error("Usage: nexus pkg install <name[@version]>"); process.exit(1); }
  const [name, reqVer] = spec.split("@");
  const idx = loadIndex();
  const entry = idx.packages[name];
  if (!entry) { console.error(`[nexus pkg] Package not found: ${name}`); process.exit(1); }
  const ver = reqVer || Object.keys(entry.versions).sort().pop();
  const info = entry.versions[ver];
  if (!info) { console.error(`[nexus pkg] Version not found: ${name}@${ver}`); process.exit(1); }
  const src = path.join(REG_ROOT, "packages", name, ver);
  const dst = path.join(process.cwd(), "nexus_modules", name);
  fs.rmSync(dst, { recursive: true, force: true });
  copyDir(src, dst);
  const actual = hashDir(dst);
  if (actual !== info.sha256) { console.error("[nexus pkg] SHA-256 mismatch on install!"); process.exit(1); }
  const lockPath = path.join(process.cwd(), "nexus.lock");
  const lock = fs.existsSync(lockPath) ? JSON.parse(fs.readFileSync(lockPath, "utf8")) : { lockfileVersion: 1, packages: {} };
  lock.packages[name] = { version: ver, sha256: actual };
  fs.writeFileSync(lockPath, JSON.stringify(lock, null, 2));
  console.log(`[nexus pkg] Installed ${name}@${ver} -> nexus_modules/${name} (SHA-256 verified, nexus.lock updated)`);
} else if (cmd === "verify") {
  const lockPath = path.join(process.cwd(), "nexus.lock");
  if (!fs.existsSync(lockPath)) { console.error("[nexus pkg] Missing nexus.lock"); process.exit(1); }
  const lock = JSON.parse(fs.readFileSync(lockPath, "utf8"));
  for (const [name, info] of Object.entries(lock.packages || {})) {
    const dst = path.join(process.cwd(), "nexus_modules", name);
    if (!fs.existsSync(dst)) { console.error(`[nexus pkg] Missing installed package: ${name}`); process.exit(1); }
    const actual = hashDir(dst);
    if (actual !== info.sha256) { console.error(`[nexus pkg] INTEGRITY TAMPER DETECTED in ${name}!`); process.exit(1); }
  }
  console.log(`[nexus pkg] Lockfile verified 100% intact (${Object.keys(lock.packages || {}).length} packages).`);
} else {
  console.log("Usage: nexus pkg <publish [dir] | search [query] | install <name[@ver]> | verify>");
}