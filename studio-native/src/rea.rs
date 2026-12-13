//! REA — the RUNEX binary workbench.
//!
//! Real parsers for PE32/PE32+, ELF64, and Mach-O 64. Everything is bounds
//! checked: a truncated or hostile file produces a clean `Unknown` result, never
//! a panic. Section entropy, SHA-256 hashes, printable strings, and hex dumps
//! are computed locally with no external crates.

use std::fs;
use std::io;
use std::path::{Path, PathBuf};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum BinaryFormat {
    Pe32,
    Pe32Plus,
    Elf64,
    MachO64,
    Unknown,
}

impl BinaryFormat {
    pub fn label(self) -> &'static str {
        match self {
            BinaryFormat::Pe32 => "PE32",
            BinaryFormat::Pe32Plus => "PE32+",
            BinaryFormat::Elf64 => "ELF64",
            BinaryFormat::MachO64 => "Mach-O 64",
            BinaryFormat::Unknown => "Unknown",
        }
    }

    pub fn is_executable(self) -> bool {
        !matches!(self, BinaryFormat::Unknown)
    }
}

#[derive(Clone, Debug)]
pub struct SectionInfo {
    pub name: String,
    pub address: u64,
    pub size: u64,
    pub offset: u64,
    pub entropy: f32,
    pub flags: String,
    pub sha256: String,
    /// Virtual size for PE, memory size for ELF/Mach-O, when available.
    pub virtual_size: u64,
}

impl SectionInfo {
    pub fn has_code(self: &Self) -> bool {
        let f = self.flags.to_ascii_lowercase();
        f.contains('x') || f.contains("code") || f.contains("exec")
    }

    pub fn has_data(self: &Self) -> bool {
        let f = self.flags.to_ascii_lowercase();
        f.contains('w') || f.contains("data")
    }

    pub fn entropy_ratio(&self) -> f32 {
        (self.entropy / 8.0).clamp(0.0, 1.0)
    }
}

#[derive(Clone, Debug)]
pub struct BinaryString {
    pub offset: u64,
    pub value: String,
}

#[derive(Clone, Debug)]
pub struct HexRow {
    pub offset: u64,
    pub bytes: Vec<u8>,
    pub ascii: String,
}

impl HexRow {
    pub fn hex(&self) -> String {
        let mut out = String::with_capacity(self.bytes.len() * 3);
        for (i, b) in self.bytes.iter().enumerate() {
            if i > 0 && i % 8 == 0 {
                out.push(' ');
            }
            out.push_str(&format!("{b:02x} "));
        }
        out.trim_end().to_string()
    }
}

#[derive(Clone, Debug)]
pub struct BinaryInfo {
    pub path: String,
    pub file_name: String,
    pub size: u64,
    pub format: BinaryFormat,
    pub arch: String,
    pub entry: u64,
    pub image_base: u64,
    pub sections: Vec<SectionInfo>,
    pub sha256: String,
    pub entropy: f32,
    pub strings: Vec<BinaryString>,
    pub preview: Vec<HexRow>,
    pub notes: Vec<String>,
}

impl BinaryInfo {
    pub fn section(&self, name: &str) -> Option<&SectionInfo> {
        self.sections.iter().find(|s| s.name == name)
    }

    pub fn code_sections(&self) -> usize {
        self.sections.iter().filter(|s| s.has_code()).count()
    }

    pub fn high_entropy_sections(&self) -> usize {
        self.sections.iter().filter(|s| s.entropy >= 7.2).count()
    }

    pub fn string_count(&self) -> usize {
        self.strings.len()
    }
}

#[derive(Clone, Debug, Default)]
pub struct ReaReport {
    pub info: Option<BinaryInfo>,
    pub error: Option<String>,
}

impl ReaReport {
    pub fn ok(info: BinaryInfo) -> Self {
        Self {
            info: Some(info),
            error: None,
        }
    }

    pub fn err(message: impl Into<String>) -> Self {
        Self {
            info: None,
            error: Some(message.into()),
        }
    }
}

// ---------------------------------------------------------------------------
// Bounds-checked little-endian readers.
// ---------------------------------------------------------------------------

fn read_u16(data: &[u8], at: usize) -> Option<u16> {
    let bytes = data.get(at..at.checked_add(2)?)?;
    Some(u16::from_le_bytes([bytes[0], bytes[1]]))
}

fn read_u32(data: &[u8], at: usize) -> Option<u32> {
    let bytes = data.get(at..at.checked_add(4)?)?;
    Some(u32::from_le_bytes([bytes[0], bytes[1], bytes[2], bytes[3]]))
}

fn read_u64(data: &[u8], at: usize) -> Option<u64> {
    let bytes = data.get(at..at.checked_add(8)?)?;
    Some(u64::from_le_bytes([
        bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
    ]))
}

fn c_string(bytes: &[u8]) -> String {
    let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
    String::from_utf8_lossy(&bytes[..end]).trim().to_string()
}

fn checked_slice(data: &[u8], offset: u64, size: u64) -> &[u8] {
    let Ok(start) = usize::try_from(offset) else {
        return &[];
    };
    let Ok(len) = usize::try_from(size) else {
        return &[];
    };
    let end = start.saturating_add(len).min(data.len());
    if start >= data.len() {
        return &[];
    }
    &data[start..end]
}

// ---------------------------------------------------------------------------
// SHA-256 (FIPS 180-4), implemented locally so the IDE has zero extra deps.
// ---------------------------------------------------------------------------

const SHA256_K: [u32; 64] = [
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
];

pub fn sha256_hex(data: &[u8]) -> String {
    let mut h: [u32; 8] = [
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab,
        0x5be0cd19,
    ];
    let bit_len = (data.len() as u64).wrapping_mul(8);
    let mut padded = Vec::with_capacity(data.len() + 72);
    padded.extend_from_slice(data);
    padded.push(0x80);
    while padded.len() % 64 != 56 {
        padded.push(0);
    }
    padded.extend_from_slice(&bit_len.to_be_bytes());

    for chunk in padded.chunks_exact(64) {
        let mut w = [0u32; 64];
        for i in 0..16 {
            let b = &chunk[i * 4..i * 4 + 4];
            w[i] = u32::from_be_bytes([b[0], b[1], b[2], b[3]]);
        }
        for i in 16..64 {
            let s0 = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ (w[i - 15] >> 3);
            let s1 = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16]
                .wrapping_add(s0)
                .wrapping_add(w[i - 7])
                .wrapping_add(s1);
        }
        let (mut a, mut b, mut c, mut d) = (h[0], h[1], h[2], h[3]);
        let (mut e, mut f, mut g, mut hh) = (h[4], h[5], h[6], h[7]);
        for i in 0..64 {
            let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
            let ch = (e & f) ^ ((!e) & g);
            let t1 = hh
                .wrapping_add(s1)
                .wrapping_add(ch)
                .wrapping_add(SHA256_K[i])
                .wrapping_add(w[i]);
            let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
            let maj = (a & b) ^ (a & c) ^ (b & c);
            let t2 = s0.wrapping_add(maj);
            hh = g;
            g = f;
            f = e;
            e = d.wrapping_add(t1);
            d = c;
            c = b;
            b = a;
            a = t1.wrapping_add(t2);
        }
        h[0] = h[0].wrapping_add(a);
        h[1] = h[1].wrapping_add(b);
        h[2] = h[2].wrapping_add(c);
        h[3] = h[3].wrapping_add(d);
        h[4] = h[4].wrapping_add(e);
        h[5] = h[5].wrapping_add(f);
        h[6] = h[6].wrapping_add(g);
        h[7] = h[7].wrapping_add(hh);
    }
    let mut out = String::with_capacity(64);
    for word in h {
        out.push_str(&format!("{word:08x}"));
    }
    out
}

/// Shannon entropy in bits per byte (0.0 ..= 8.0).
pub fn entropy(data: &[u8]) -> f32 {
    if data.is_empty() {
        return 0.0;
    }
    let mut counts = [0u64; 256];
    for &b in data {
        counts[b as usize] += 1;
    }
    let len = data.len() as f64;
    let mut e = 0.0f64;
    for &count in &counts {
        if count > 0 {
            let p = count as f64 / len;
            e -= p * p.log2();
        }
    }
    e as f32
}

/// Extract printable ASCII runs. Offsets are file offsets.
pub fn extract_strings(data: &[u8], min_len: usize, max_count: usize) -> Vec<BinaryString> {
    let min_len = min_len.max(1);
    let mut out = Vec::new();
    let mut start: Option<usize> = None;
    for (i, &b) in data.iter().enumerate() {
        let printable = (0x20..=0x7e).contains(&b) || b == b'\t';
        if printable {
            if start.is_none() {
                start = Some(i);
            }
        } else if let Some(s) = start.take() {
            if i - s >= min_len {
                out.push(BinaryString {
                    offset: s as u64,
                    value: String::from_utf8_lossy(&data[s..i]).to_string(),
                });
                if out.len() >= max_count {
                    return out;
                }
            }
        }
    }
    if let Some(s) = start {
        if data.len() - s >= min_len && out.len() < max_count {
            out.push(BinaryString {
                offset: s as u64,
                value: String::from_utf8_lossy(&data[s..]).to_string(),
            });
        }
    }
    out
}

/// Build hex rows for `len` bytes starting at `offset`.
pub fn hex_dump(data: &[u8], offset: u64, len: usize) -> Vec<HexRow> {
    let Ok(start) = usize::try_from(offset) else {
        return Vec::new();
    };
    if start >= data.len() {
        return Vec::new();
    }
    let end = start.saturating_add(len).min(data.len());
    let mut rows = Vec::new();
    let mut pos = start;
    while pos < end {
        let row_end = (pos + 16).min(end);
        let bytes = data[pos..row_end].to_vec();
        let ascii = bytes
            .iter()
            .map(|&b| {
                if (0x20..=0x7e).contains(&b) {
                    b as char
                } else {
                    '.'
                }
            })
            .collect();
        rows.push(HexRow {
            offset: pos as u64,
            bytes,
            ascii,
        });
        pos = row_end;
    }
    rows
}

/// Read a hex window straight from disk without loading the whole file into UI
/// memory. Intended to be called from a worker thread.
pub fn hex_window(path: &Path, offset: u64, len: usize) -> io::Result<Vec<HexRow>> {
    use std::io::{Read, Seek, SeekFrom};
    let mut file = fs::File::open(path)?;
    let file_len = file.metadata()?.len();
    if offset >= file_len {
        return Ok(Vec::new());
    }
    file.seek(SeekFrom::Start(offset))?;
    let mut buf = vec![0u8; len.min(64 * 1024)];
    let read = file.read(&mut buf)?;
    buf.truncate(read);
    Ok(hex_dump_at(&buf, offset))
}

fn hex_dump_at(buf: &[u8], base: u64) -> Vec<HexRow> {
    let mut rows = hex_dump(buf, 0, buf.len());
    for row in &mut rows {
        row.offset += base;
    }
    rows
}

fn arch_for_pe(machine: u16) -> String {
    match machine {
        0x014c => "x86 (i386)".into(),
        0x8664 => "x86-64".into(),
        0x01c0 | 0x01c4 => "ARM".into(),
        0xaa64 => "ARM64".into(),
        0x0200 => "Itanium".into(),
        0x5032 => "RISC-V 32".into(),
        0x5064 => "RISC-V 64".into(),
        other => format!("machine 0x{other:04x}"),
    }
}

fn arch_for_elf(machine: u16) -> String {
    match machine {
        3 => "x86".into(),
        62 => "x86-64".into(),
        40 => "ARM".into(),
        183 => "ARM64".into(),
        243 => "RISC-V".into(),
        21 => "PowerPC64".into(),
        8 => "MIPS".into(),
        22 => "S390".into(),
        other => format!("machine {other}"),
    }
}

fn arch_for_macho(cputype: u32) -> String {
    match cputype {
        0x0100_0007 => "x86-64".into(),
        0x0100_000c => "ARM64".into(),
        7 => "x86".into(),
        12 => "ARM".into(),
        0x0200_000c => "ARM64e".into(),
        other => format!("cputype 0x{other:08x}"),
    }
}

fn pe_flags(characteristics: u32) -> String {
    let mut parts = Vec::new();
    if characteristics & 0x0000_0020 != 0 {
        parts.push("CODE");
    }
    if characteristics & 0x2000_0000 != 0 {
        parts.push("EXEC");
    }
    if characteristics & 0x4000_0000 != 0 {
        parts.push("READ");
    }
    if characteristics & 0x8000_0000 != 0 {
        parts.push("WRITE");
    }
    if characteristics & 0x0000_0040 != 0 {
        parts.push("DATA");
    }
    if characteristics & 0x0000_0080 != 0 {
        parts.push("BSS");
    }
    if parts.is_empty() {
        format!("0x{characteristics:08x}")
    } else {
        parts.join(" ")
    }
}

fn elf_flags(flags: u64) -> String {
    let mut parts = Vec::new();
    if flags & 1 != 0 {
        parts.push("W");
    }
    if flags & 2 != 0 {
        parts.push("A");
    }
    if flags & 4 != 0 {
        parts.push("X");
    }
    if parts.is_empty() {
        "-".into()
    } else {
        parts.join(" ")
    }
}

fn add_section(
    data: &[u8],
    out: &mut Vec<SectionInfo>,
    name: String,
    address: u64,
    size: u64,
    offset: u64,
    virtual_size: u64,
    flags: String,
) {
    let bytes = checked_slice(data, offset, size);
    out.push(SectionInfo {
        name,
        address,
        size: size.min(bytes.len() as u64).max(0),
        offset,
        entropy: entropy(bytes),
        flags,
        sha256: sha256_hex(bytes),
        virtual_size,
    });
}

// ---------------------------------------------------------------------------
// PE
// ---------------------------------------------------------------------------

fn parse_pe(data: &[u8]) -> Option<(BinaryFormat, String, u64, u64, Vec<SectionInfo>)> {
    if data.len() < 64 || &data[..2] != b"MZ" {
        return None;
    }
    let pe = read_u32(data, 0x3c)? as usize;
    if data.get(pe..pe.checked_add(4)?)? != b"PE\0\0" {
        return None;
    }
    let coff = pe + 4;
    let machine = read_u16(data, coff)?;
    let num_sections = read_u16(data, coff + 2)? as usize;
    let opt_size = read_u16(data, coff + 16)? as usize;
    let opt = coff + 20;
    let magic = read_u16(data, opt)?;
    let format = match magic {
        0x10b => BinaryFormat::Pe32,
        0x20b => BinaryFormat::Pe32Plus,
        _ => return None,
    };
    let entry_rva = read_u32(data, opt + 16)? as u64;
    let (image_base, entry) = if format == BinaryFormat::Pe32Plus {
        let base = read_u64(data, opt + 24)?;
        (base, base.wrapping_add(entry_rva))
    } else {
        let base = read_u32(data, opt + 28)? as u64;
        (base, base.wrapping_add(entry_rva))
    };
    if num_sections > 96 {
        return None;
    }
    let sections_start = opt.checked_add(opt_size)?;
    let mut sections = Vec::with_capacity(num_sections);
    for i in 0..num_sections {
        let at = sections_start.checked_add(i.checked_mul(40)?)?;
        let name = c_string(data.get(at..at + 8)?);
        let virtual_size = read_u32(data, at + 8)? as u64;
        let address = read_u32(data, at + 12)? as u64;
        let raw_size = read_u32(data, at + 16)? as u64;
        let raw_offset = read_u32(data, at + 20)? as u64;
        let characteristics = read_u32(data, at + 36)?;
        if raw_offset == 0 || raw_size == 0 {
            add_section(
                data,
                &mut sections,
                name,
                image_base.wrapping_add(address),
                0,
                0,
                virtual_size,
                pe_flags(characteristics),
            );
            continue;
        }
        add_section(
            data,
            &mut sections,
            name,
            image_base.wrapping_add(address),
            raw_size,
            raw_offset,
            virtual_size,
            pe_flags(characteristics),
        );
    }
    Some((format, arch_for_pe(machine), entry, image_base, sections))
}

// ---------------------------------------------------------------------------
// ELF64
// ---------------------------------------------------------------------------

fn parse_elf(data: &[u8]) -> Option<(BinaryFormat, String, u64, u64, Vec<SectionInfo>)> {
    if data.len() < 64 || &data[..4] != b"\x7fELF" {
        return None;
    }
    if data[4] != 2 {
        return None; // ELF64 only
    }
    if data[5] != 1 {
        return None; // little-endian only (all supported Windows/Linux targets)
    }
    let machine = read_u16(data, 18)?;
    let entry = read_u64(data, 24)?;
    let shoff = read_u64(data, 40)? as usize;
    let shentsize = read_u16(data, 58)? as usize;
    let shnum = read_u16(data, 60)? as usize;
    let shstrndx = read_u16(data, 62)? as usize;
    if shnum == 0 || shentsize < 64 || shnum > 4096 {
        return None;
    }

    let section_header = |index: usize| -> Option<usize> {
        if index >= shnum {
            return None;
        }
        shoff.checked_add(index.checked_mul(shentsize)?)
    };

    let shstr = section_header(shstrndx)?;
    let str_offset = read_u64(data, shstr + 24)? as usize;
    let str_size = read_u64(data, shstr + 32)? as usize;
    let strtab = data.get(str_offset..str_offset.checked_add(str_size)?)?;
    let name_at = |index: usize| -> String {
        let Some(at) = section_header(index) else {
            return String::new();
        };
        let Some(name_off) = read_u32(data, at) else {
            return String::new();
        };
        let Ok(name_off) = usize::try_from(name_off) else {
            return String::new();
        };
        if name_off >= strtab.len() {
            return String::new();
        }
        c_string(&strtab[name_off..])
    };

    let mut sections = Vec::new();
    for i in 1..shnum {
        let Some(at) = section_header(i) else { continue };
        let name = name_at(i);
        let sh_type = read_u32(data, at + 4).unwrap_or(0);
        let flags = read_u64(data, at + 8).unwrap_or(0);
        let address = read_u64(data, at + 16).unwrap_or(0);
        let offset = read_u64(data, at + 24).unwrap_or(0);
        let size = read_u64(data, at + 32).unwrap_or(0);
        let actual = if sh_type == 8 {
            // SHT_NOBITS occupies no file bytes.
            0
        } else {
            size
        };
        add_section(
            data,
            &mut sections,
            if name.is_empty() {
                format!("section{i}")
            } else {
                name
            },
            address,
            actual,
            offset,
            size,
            elf_flags(flags),
        );
    }
    Some((
        BinaryFormat::Elf64,
        arch_for_elf(machine),
        entry,
        0,
        sections,
    ))
}

// ---------------------------------------------------------------------------
// Mach-O 64
// ---------------------------------------------------------------------------

fn parse_macho(data: &[u8]) -> Option<(BinaryFormat, String, u64, u64, Vec<SectionInfo>)> {
    if data.len() < 32 {
        return None;
    }
    let magic = read_u32(data, 0)?;
    if magic != 0xfeed_facf {
        return None;
    }
    let cputype = read_u32(data, 4)?;
    let ncmds = read_u32(data, 16)? as usize;
    if ncmds == 0 || ncmds > 4096 {
        return None;
    }
    let mut offset = 32usize;
    let mut sections = Vec::new();
    let mut base = 0u64;
    let mut entry = 0u64;
    for _ in 0..ncmds {
        let cmd = read_u32(data, offset)?;
        let cmdsize = read_u32(data, offset + 4)? as usize;
        if cmdsize < 8 || offset.checked_add(cmdsize)? > data.len() {
            break;
        }
        match cmd {
            0x19 => {
                // LC_SEGMENT_64
                let vmaddr = read_u64(data, offset + 24).unwrap_or(0);
                let fileoff = read_u64(data, offset + 40).unwrap_or(0);
                let filesize = read_u64(data, offset + 48).unwrap_or(0);
                let nsects = read_u32(data, offset + 64).unwrap_or(0) as usize;
                let segname = c_string(&data[offset + 8..offset + 24]);
                if segname == "__TEXT" && base == 0 {
                    base = vmaddr;
                }
                if nsects > 0 && nsects <= 4096 {
                    let mut sects = offset + 72;
                    for _ in 0..nsects {
                        if sects.checked_add(80)? > offset + cmdsize {
                            break;
                        }
                        let sectname = c_string(&data[sects..sects + 16]);
                        let addr = read_u64(data, sects + 32).unwrap_or(0);
                        let size = read_u64(data, sects + 40).unwrap_or(0);
                        let sec_offset = read_u32(data, sects + 48).unwrap_or(0) as u64;
                        let flags = read_u32(data, sects + 64).unwrap_or(0);
                        add_section(
                            data,
                            &mut sections,
                            if segname.is_empty() {
                                sectname
                            } else {
                                format!("{segname},{sectname}")
                            },
                            addr,
                            size,
                            sec_offset,
                            size,
                            format!("0x{flags:08x}"),
                        );
                        sects += 80;
                    }
                }
                let _ = (fileoff, filesize);
            }
            0x8000_0028 => {
                // LC_MAIN: record the offset; the base segment may come later.
                if let Some(entryoff) = read_u64(data, offset + 8) {
                    entry = entryoff;
                }
            }
            _ => {}
        }
        offset = offset.checked_add(cmdsize)?;
    }
    if entry != 0 {
        entry = base.wrapping_add(entry);
    } else if base != 0 {
        entry = base;
    }
    Some((
        BinaryFormat::MachO64,
        arch_for_macho(cputype),
        entry,
        base,
        sections,
    ))
}

// ---------------------------------------------------------------------------
// Public analysis entry points.
// ---------------------------------------------------------------------------

/// Analyse an in-memory image. `path` is used only for display.
pub fn analyze_bytes(path: &Path, data: &[u8]) -> BinaryInfo {
    let mut notes = Vec::new();
    let parsed = parse_pe(data)
        .or_else(|| parse_elf(data))
        .or_else(|| parse_macho(data));
    let (format, arch, entry, image_base, mut sections) = match parsed {
        Some(p) => p,
        None => {
            notes.push(
                "No PE, ELF64, or Mach-O 64 header recognised. Showing raw bytes, strings, and hashes."
                    .to_string(),
            );
            (BinaryFormat::Unknown, "unknown".to_string(), 0, 0, Vec::new())
        }
    };
    if sections.is_empty() && format != BinaryFormat::Unknown {
        notes.push("The header parsed, but it declares no usable sections.".to_string());
    }
    if sections.iter().any(|s| s.size == 0 && s.virtual_size > 0) {
        notes.push("One or more uninitialised sections report virtual size only.".to_string());
    }
    sections.sort_by(|a, b| a.address.cmp(&b.address));
    let preview = hex_dump(data, 0, 512);
    let strings = extract_strings(data, 4, 5000);
    let file_name = path
        .file_name()
        .and_then(|s| s.to_str())
        .unwrap_or("binary")
        .to_string();
    BinaryInfo {
        path: path.display().to_string(),
        file_name,
        size: data.len() as u64,
        format,
        arch,
        entry,
        image_base,
        sections,
        sha256: sha256_hex(data),
        entropy: entropy(data),
        strings,
        preview,
        notes,
    }
}

/// Analyse a file from disk. Worker-thread only.
pub fn analyze_file(path: &Path) -> ReaReport {
    match fs::read(path) {
        Ok(data) => ReaReport::ok(analyze_bytes(path, &data)),
        Err(e) => ReaReport::err(format!("Could not read {}: {e}", path.display())),
    }
}

/// Resolve the output directory used by exported reports/binaries.
pub fn default_out_dir(workspace: &Path) -> PathBuf {
    workspace.join("out")
}

#[cfg(test)]
mod tests {
    use super::*;

    fn put_u16(buf: &mut [u8], at: usize, v: u16) {
        buf[at..at + 2].copy_from_slice(&v.to_le_bytes());
    }
    fn put_u32(buf: &mut [u8], at: usize, v: u32) {
        buf[at..at + 4].copy_from_slice(&v.to_le_bytes());
    }
    fn put_u64(buf: &mut [u8], at: usize, v: u64) {
        buf[at..at + 8].copy_from_slice(&v.to_le_bytes());
    }

    fn synthetic_pe() -> Vec<u8> {
        let mut b = vec![0u8; 0x300];
        b[0..2].copy_from_slice(b"MZ");
        put_u32(&mut b, 0x3c, 0x80);
        b[0x80..0x84].copy_from_slice(b"PE\0\0");
        put_u16(&mut b, 0x84, 0x8664);
        put_u16(&mut b, 0x86, 1);
        put_u16(&mut b, 0x94, 240);
        let opt = 0x98;
        put_u16(&mut b, opt, 0x20b);
        put_u32(&mut b, opt + 16, 0x1000);
        put_u64(&mut b, opt + 24, 0x1_4000_0000);
        let sec = opt + 240;
        b[sec..sec + 5].copy_from_slice(b".text");
        put_u32(&mut b, sec + 8, 0x40);
        put_u32(&mut b, sec + 12, 0x1000);
        put_u32(&mut b, sec + 16, 0x10);
        put_u32(&mut b, sec + 20, 0x200);
        put_u32(&mut b, sec + 36, 0x6000_0020);
        for i in 0..0x10 {
            b[0x200 + i] = (i as u8) * 3;
        }
        b
    }

    fn synthetic_elf() -> Vec<u8> {
        let mut b = vec![0u8; 0x300];
        b[0..4].copy_from_slice(b"\x7fELF");
        b[4] = 2;
        b[5] = 1;
        b[6] = 1;
        put_u16(&mut b, 16, 2);
        put_u16(&mut b, 18, 62);
        put_u64(&mut b, 24, 0x401000);
        put_u64(&mut b, 40, 0x80);
        put_u16(&mut b, 58, 64);
        put_u16(&mut b, 60, 3);
        put_u16(&mut b, 62, 2);
        // Section 0: null
        // Section 1: .text
        let sh1 = 0x80 + 64;
        put_u32(&mut b, sh1, 1);
        put_u32(&mut b, sh1 + 4, 1);
        put_u64(&mut b, sh1 + 8, 6);
        put_u64(&mut b, sh1 + 16, 0x401000);
        put_u64(&mut b, sh1 + 24, 0x200);
        put_u64(&mut b, sh1 + 32, 16);
        // Section 2: .shstrtab
        let sh2 = 0x80 + 128;
        put_u32(&mut b, sh2, 7);
        put_u32(&mut b, sh2 + 4, 3);
        put_u64(&mut b, sh2 + 24, 0x180);
        put_u64(&mut b, sh2 + 32, 17);
        b[0x180..0x191].copy_from_slice(b"\0.text\0.shstrtab\0");
        for i in 0..16 {
            b[0x200 + i] = 0x90 + i as u8;
        }
        b
    }

    fn synthetic_macho() -> Vec<u8> {
        let mut b = vec![0u8; 0x1100];
        put_u32(&mut b, 0, 0xfeed_facf);
        put_u32(&mut b, 4, 0x0100_0007);
        put_u32(&mut b, 12, 2);
        put_u32(&mut b, 16, 2);
        // LC_SEGMENT_64 at 32, size 72 + 80
        let seg = 32usize;
        put_u32(&mut b, seg, 0x19);
        put_u32(&mut b, seg + 4, 152);
        b[seg + 8..seg + 14].copy_from_slice(b"__TEXT");
        put_u64(&mut b, seg + 24, 0x1_0000_0000);
        put_u64(&mut b, seg + 40, 0);
        put_u64(&mut b, seg + 48, 0x1100);
        put_u32(&mut b, seg + 64, 1);
        let sect = seg + 72;
        b[sect..sect + 6].copy_from_slice(b"__text");
        b[sect + 16..sect + 22].copy_from_slice(b"__TEXT");
        put_u64(&mut b, sect + 32, 0x1_0000_0f00);
        put_u64(&mut b, sect + 40, 16);
        put_u32(&mut b, sect + 48, 0x1000);
        // LC_MAIN at 32 + 152
        let main = 32 + 152;
        put_u32(&mut b, main, 0x8000_0028);
        put_u32(&mut b, main + 4, 24);
        put_u64(&mut b, main + 8, 0xf00);
        for i in 0..16 {
            b[0x1000 + i] = 0xc3;
        }
        b
    }

    #[test]
    fn sha256_known_vectors() {
        assert_eq!(
            sha256_hex(b""),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
        );
        assert_eq!(
            sha256_hex(b"abc"),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        );
        assert_eq!(
            sha256_hex(b"The quick brown fox jumps over the lazy dog"),
            "d7a8fbb307d7809469ca9abcb0082e4f8d5651e46d3cdb762d02d0bf37c9e592"
        );
    }

    #[test]
    fn entropy_bounds_and_values() {
        assert_eq!(entropy(&[]), 0.0);
        assert_eq!(entropy(&[7u8; 1024]), 0.0);
        let uniform: Vec<u8> = (0..=255u8).cycle().take(256 * 64).collect();
        let e = entropy(&uniform);
        assert!((e - 8.0).abs() < 0.001, "entropy was {e}");
    }

    #[test]
    fn hex_and_strings() {
        let data = b"\x00hello world\x00\x01\x02rust\x00";
        let strings = extract_strings(data, 4, 10);
        assert_eq!(strings[0].value, "hello world");
        assert_eq!(strings[0].offset, 1);
        assert!(strings.iter().any(|s| s.value == "rust"));
        let rows = hex_dump(b"ABCDEFGHIJKLMNOP", 0, 32);
        assert_eq!(rows.len(), 1);
        assert_eq!(rows[0].ascii, "ABCDEFGHIJKLMNOP");
        assert!(rows[0].hex().starts_with("41 42 43 44"));
        let rows = hex_dump(b"0123456789abcdef0123456789abcdef", 8, 8);
        assert_eq!(rows[0].offset, 8);
        assert_eq!(rows[0].ascii, "89abcdef");
    }

    #[test]
    fn parses_synthetic_pe64() {
        let data = synthetic_pe();
        let info = analyze_bytes(Path::new("demo.exe"), &data);
        assert_eq!(info.format, BinaryFormat::Pe32Plus);
        assert_eq!(info.arch, "x86-64");
        assert_eq!(info.entry, 0x1_4000_1000);
        assert_eq!(info.image_base, 0x1_4000_0000);
        assert_eq!(info.sections.len(), 1);
        let text = info.section(".text").unwrap();
        assert_eq!(text.address, 0x1_4000_1000);
        assert_eq!(text.size, 0x10);
        assert!(text.flags.contains("CODE"));
        assert!(text.flags.contains("EXEC"));
        assert!(text.sha256.len() == 64);
        assert_eq!(info.sha256, sha256_hex(&data));
        assert!(info.strings.iter().any(|s| s.value == ".text"));
    }

    #[test]
    fn parses_synthetic_elf64() {
        let data = synthetic_elf();
        let info = analyze_bytes(Path::new("demo.elf"), &data);
        assert_eq!(info.format, BinaryFormat::Elf64);
        assert_eq!(info.arch, "x86-64");
        assert_eq!(info.entry, 0x401000);
        assert_eq!(info.sections.len(), 2);
        let text = info.section(".text").unwrap();
        assert_eq!(text.address, 0x401000);
        assert_eq!(text.size, 16);
        assert!(text.flags.contains('X'));
        assert_eq!(text.offset, 0x200);
        assert!(info.section(".shstrtab").is_some());
    }

    #[test]
    fn parses_synthetic_macho64() {
        let data = synthetic_macho();
        let info = analyze_bytes(Path::new("demo.macho"), &data);
        assert_eq!(info.format, BinaryFormat::MachO64);
        assert_eq!(info.arch, "x86-64");
        assert_eq!(info.entry, 0x1_0000_0f00);
        assert_eq!(info.image_base, 0x1_0000_0000);
        let text = info.section("__TEXT,__text").unwrap();
        assert_eq!(text.size, 16);
        assert_eq!(text.offset, 0x1000);
        assert_eq!(text.sha256, sha256_hex(&[0xc3; 16]));
    }

    #[test]
    fn rejects_garbage_and_truncated_files() {
        for bytes in [
            vec![],
            b"not a binary".to_vec(),
            vec![0u8; 4096],
            synthetic_pe()[..0x90].to_vec(),
            synthetic_elf()[..48].to_vec(),
            synthetic_macho()[..24].to_vec(),
        ] {
            let info = analyze_bytes(Path::new("x"), &bytes);
            assert_eq!(info.format, BinaryFormat::Unknown);
            assert_eq!(info.size, bytes.len() as u64);
        }
    }

    #[test]
    fn analyze_file_roundtrip_and_errors() {
        let dir = std::env::temp_dir().join(format!(
            "runex-rea-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("demo.bin");
        std::fs::write(&path, synthetic_pe()).unwrap();
        let report = analyze_file(&path);
        assert!(report.error.is_none());
        assert_eq!(report.info.unwrap().format, BinaryFormat::Pe32Plus);
        let missing = analyze_file(&dir.join("nope.bin"));
        assert!(missing.error.is_some());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn hex_window_reads_slice() {
        let dir = std::env::temp_dir().join(format!(
            "runex-hex-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("x.bin");
        std::fs::write(&path, b"0123456789abcdefXYZ").unwrap();
        let rows = hex_window(&path, 10, 16).unwrap();
        assert_eq!(rows[0].offset, 10);
        assert_eq!(rows[0].ascii, "abcdefXYZ");
        let _ = std::fs::remove_dir_all(&dir);
    }
}
