#!/usr/bin/env node
// NEXUS v25.0.0 Automatic C-Header FFI Binding Generator (`nexus bindgen <header.h> <dll_or_so> <out.nxd>`)
const fs = require("fs");
const args = process.argv.slice(2);
if (args.length < 3) {
  console.error("Usage: nexus bindgen <header.h> <library.dll|lib.so> <output.nxd>");
  process.exit(1);
}
const [hdrPath, libName, outPath] = args;
const raw = fs.readFileSync(hdrPath, "utf8")
  .replace(/\/\*[\s\S]*?\*\//g, "")
  .replace(/\/\/[^\n]*/g, "")
  .replace(/^\s*#.*$/gm, "");

const sigRe = /\b((?:unsigned\s+|signed\s+|const\s+)?(?:void|int|long|short|char|double|float|size_t|int64_t|uint64_t|uint32_t|int32_t|DWORD|BOOL)(?:\s*\*)*)\s+([A-Za-z_]\w*)\s*\(([^)]*)\)\s*;/g;
const fns = [];
let m;
while ((m = sigRe.exec(raw)) !== null) {
  const retC = m[1].trim(), name = m[2].trim(), paramsRaw = m[3].trim();
  const retKind = /\b(double|float)\b/.test(retC) ? "d" : "i";
  const params = (!paramsRaw || paramsRaw === "void") ? [] : paramsRaw.split(",").map((p, idx) => {
    const clean = p.trim();
    const kind = /char\s*\*/.test(clean) ? "s" : (/\b(double|float)\b/.test(clean) ? "d" : "i");
    const pm = clean.match(/([A-Za-z_]\w*)$/);
    return { name: pm ? pm[1] : `arg${idx}`, ctype: clean, kind };
  });
  fns.push({ name, retC, retKind, params });
}

let out = `// Auto-generated NEXUS v25.0.0 C-Header FFI Bindings from ${hdrPath}\n`;
out += `// Target Native Library: ${libName} (${fns.length} functions bound)\n\n`;
out += `_LIB = ffi_open_lib("${libName.replace(/\\/g, "\\\\")}")\n`;
out += `assert(_LIB > 0, "Failed to open native library: ${libName}")\n\n`;

for (const fn of fns) {
  const pnames = fn.params.map(p => p.name).join(", ");
  const sig = fn.params.length === 0 ? fn.retKind : `${fn.retKind}:${fn.params.map(p => p.kind).join("")}`;
  out += `// C signature: ${fn.retC} ${fn.name}(${fn.params.map(p => p.ctype).join(", ") || "void"})\n`;
  if (fn.params.length === 0) {
    out += `fn ${fn.name}() {\n    return ffi_invoke(_LIB, "${fn.name}", "${sig}")\n}\n\n`;
  } else {
    out += `fn ${fn.name}(${pnames}) {\n    return ffi_invoke(_LIB, "${fn.name}", "${sig}", ${pnames})\n}\n\n`;
  }
}

fs.writeFileSync(outPath, out, "utf8");
console.log(`[nexus bindgen] Parsed ${hdrPath} -> generated ${outPath} (${fns.length} C functions bound to ${libName})`);