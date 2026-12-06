/*
 * NEXUS v10.1.0 -- Native Clean-Room 64-bit Mach-O Executable Backend
 * Supports Apple x86_64 (--target macho-x64) and Apple Silicon ARM64 (--target macho-arm64),
 * with LC_SYMTAB nlist_64 function symbols and DWARF-4 __DWARF debug sections (-g).
 */
#include "codegen.h"

static void mo_pad16(NxBinBuf *b, const char *s) {
    char buf[16];
    memset(buf, 0, sizeof(buf));
    if (s) {
        size_t n = strlen(s);
        if (n > 16) n = 16;
        memcpy(buf, s, n);
    }
    nxb_bytes(b, buf, 16);
}

static void mo_emit_seg64(NxBinBuf *b, const char *segname, uint64_t vmaddr, uint64_t vmsize,
                          uint64_t fileoff, uint64_t filesize, uint32_t maxprot, uint32_t initprot,
                          uint32_t nsects) {
    nxb_u32(b, 0x19U); /* LC_SEGMENT_64 */
    nxb_u32(b, 72U + nsects * 80U);
    mo_pad16(b, segname);
    nxb_u64(b, vmaddr);
    nxb_u64(b, vmsize);
    nxb_u64(b, fileoff);
    nxb_u64(b, filesize);
    nxb_u32(b, maxprot);
    nxb_u32(b, initprot);
    nxb_u32(b, nsects);
    nxb_u32(b, 0U);
}

static void mo_emit_sect64(NxBinBuf *b, const char *sectname, const char *segname,
                           uint64_t addr, uint64_t size, uint32_t offset,
                           uint32_t align_pow2, uint32_t flags) {
    mo_pad16(b, sectname);
    mo_pad16(b, segname);
    nxb_u64(b, addr);
    nxb_u64(b, size);
    nxb_u32(b, offset);
    nxb_u32(b, align_pow2);
    nxb_u32(b, 0U); /* reloff */
    nxb_u32(b, 0U); /* nreloc */
    nxb_u32(b, flags);
    nxb_u32(b, 0U); nxb_u32(b, 0U); nxb_u32(b, 0U);
}

static void mo_emit_nlist64(NxBinBuf *symtab, uint32_t strx, uint8_t type, uint8_t sect,
                            uint16_t desc, uint64_t val) {
    nxb_u32(symtab, strx);
    nxb_u8(symtab, type);
    nxb_u8(symtab, sect);
    nxb_u16(symtab, desc);
    nxb_u64(symtab, val);
}

static uint32_t mo_strtab_add(NxBinBuf *st, const char *prefix, const char *name) {
    uint32_t off = (uint32_t)st->len;
    if (prefix && prefix[0]) nxb_bytes(st, prefix, strlen(prefix));
    nxb_bytes(st, name, strlen(name) + 1);
    return off;
}

int nx_emit_macho_file(const IrModule *im, const char *out_path, bool is_arm64, bool debug_info) {
    NxMachRawImg img;
    memset(&img, 0, sizeof(img));
    int rc = is_arm64 ? nx_codegen_a64_sysv(im, true, &img) : nx_codegen_x64_sysv(im, true, &img);
    if (rc != 0) {
        nx_mach_raw_free(&img);
        return rc;
    }

    const uint64_t PG = 0x4000ULL;
    const uint64_t VM_BASE = 0x100000000ULL;
    const uint64_t TEXT_OFF = PG;
    const uint64_t TEXT_VA = VM_BASE + TEXT_OFF;

    uint64_t raw_code_size = (uint64_t)img.code.len;
    nxb_align(&img.code, 16);
    uint64_t cstr_off = TEXT_OFF + (uint64_t)img.code.len;
    uint64_t cstr_va  = VM_BASE + cstr_off;
    uint64_t text_end = cstr_off + (uint64_t)img.rodata.len;
    uint64_t text_seg_sz = (uint64_t)nxb_align_up((size_t)text_end, (size_t)PG);

    uint64_t data_off = text_seg_sz;
    uint64_t data_va  = VM_BASE + data_off;
    uint64_t data_seg_sz = img.data.len ? (uint64_t)nxb_align_up(img.data.len, (size_t)PG) : PG;

    /* Patch relocations in img.code for Mach-O addresses */
    for (size_t i = 0; i < img.rel_cnt; i++) {
        const NxMachReloc *r = &img.rels[i];
        if (r->kind == NX_MREL_FN || r->kind == NX_MREL_STR || r->kind == NX_MREL_GLOB) {
            uint64_t tgt_va = 0;
            if (r->kind == NX_MREL_FN)        tgt_va = TEXT_VA + img.fn_offs[r->index];
            else if (r->kind == NX_MREL_STR)  tgt_va = cstr_va + img.str_offs[r->index];
            else                              tgt_va = data_va + img.glob_offs[r->index];
            uint64_t next_rip = TEXT_VA + r->patch_off + 4;
            nxb_patch_i32(&img.code, r->patch_off, (int32_t)((int64_t)tgt_va - (int64_t)next_rip));
        } else {
            uint64_t pc = TEXT_VA + r->patch_off;
            uint64_t tgt = 0;
            if (r->kind == NX_MREL_A64_BL_FN || r->kind == NX_MREL_A64_ADRP_FN) tgt = TEXT_VA + img.fn_offs[r->index];
            else if (r->kind == NX_MREL_A64_ADRP_STR) tgt = cstr_va + img.str_offs[r->index];
            else tgt = data_va + img.glob_offs[r->index];
            if (r->kind == NX_MREL_A64_BL_FN) {
                int64_t di = ((int64_t)tgt - (int64_t)pc) / 4;
                nxb_patch_u32(&img.code, r->patch_off, 0x94000000U | (uint32_t)(di & 0x03FFFFFF));
            } else {
                int64_t pd = ((int64_t)(tgt & ~0xFFFULL) - (int64_t)(pc & ~0xFFFULL)) >> 12;
                uint32_t immlo = (uint32_t)(pd & 3);
                uint32_t immhi = (uint32_t)((pd >> 2) & 0x7FFFF);
                uint32_t rd = r->rd;
                nxb_patch_u32(&img.code, r->patch_off, 0x90000000U | (immlo << 29) | (immhi << 5) | rd);
                nxb_patch_u32(&img.code, r->patch_off + 4, 0x91000000U | ((uint32_t)(tgt & 0xFFFU) << 10) | (rd << 5) | rd);
            }
        }
    }

    NxBinBuf dbg_abbrev = {0}, dbg_info = {0}, dbg_line = {0};
    uint64_t dwarf_off = data_off + data_seg_sz;
    uint64_t dwarf_va  = VM_BASE + dwarf_off;
    uint64_t da_off = dwarf_off, di_off = dwarf_off, dl_off = dwarf_off, dwarf_seg_sz = 0;
    if (debug_info) {
        nx_build_dwarf4(im->filename, TEXT_VA, raw_code_size,
                        img.dbg_lines.items, img.dbg_lines.count,
                        img.dbg_funcs, img.dbg_func_cnt,
                        is_arm64 ? 4 : 1,
                        &dbg_abbrev, &dbg_info, &dbg_line);
        da_off = dwarf_off;
        di_off = da_off + (uint64_t)dbg_abbrev.len;
        dl_off = di_off + (uint64_t)dbg_info.len;
        size_t dtot = dbg_abbrev.len + dbg_info.len + dbg_line.len;
        dwarf_seg_sz = dtot ? (uint64_t)nxb_align_up(dtot, (size_t)PG) : PG;
    }

    uint64_t link_off = dwarf_off + dwarf_seg_sz;
    uint64_t link_va  = VM_BASE + link_off;

    /* Build LC_SYMTAB entries in __LINKEDIT */
    NxBinBuf strtab = {0}, symtab = {0};
    nxb_u8(&strtab, 0);
    uint32_t s_mh = mo_strtab_add(&strtab, "", "__mh_execute_header");
    mo_emit_nlist64(&symtab, s_mh, 0x0FU, 1U, 0x0010U, VM_BASE);
    for (size_t i = 0; i < img.dbg_func_cnt; i++) {
        const char *fnm = img.dbg_funcs[i].name ? img.dbg_funcs[i].name : "fn";
        uint32_t s_fn = mo_strtab_add(&strtab, "_", fnm);
        mo_emit_nlist64(&symtab, s_fn, 0x0FU, 1U, 0U, TEXT_VA + img.dbg_funcs[i].code_off);
    }
    nxb_align(&strtab, 8);

    uint64_t sym_off = link_off;
    uint64_t str_off = sym_off + (uint64_t)symtab.len;
    uint64_t link_file_sz = (uint64_t)(symtab.len + strtab.len);
    uint64_t link_vm_sz   = (uint64_t)nxb_align_up((size_t)link_file_sz, (size_t)PG);
    uint32_t nsyms = (uint32_t)(1 + img.dbg_func_cnt);

    NxBinBuf cmds = {0};
    mo_emit_seg64(&cmds, "__PAGEZERO", 0ULL, VM_BASE, 0ULL, 0ULL, 0U, 0U, 0U);
    mo_emit_seg64(&cmds, "__TEXT", VM_BASE, text_seg_sz, 0ULL, text_seg_sz, 5U, 5U, 2U);
    mo_emit_sect64(&cmds, "__text", "__TEXT", TEXT_VA, raw_code_size, (uint32_t)TEXT_OFF, 4U, 0x80000400U);
    mo_emit_sect64(&cmds, "__cstring", "__TEXT", cstr_va, (uint64_t)img.rodata.len, (uint32_t)cstr_off, 0U, 0x00000002U);

    mo_emit_seg64(&cmds, "__DATA", data_va, data_seg_sz, data_off, data_seg_sz, 3U, 3U, 1U);
    mo_emit_sect64(&cmds, "__data", "__DATA", data_va, (uint64_t)img.data.len, (uint32_t)data_off, 3U, 0U);

    if (debug_info) {
        mo_emit_seg64(&cmds, "__DWARF", dwarf_va, dwarf_seg_sz, dwarf_off, dwarf_seg_sz, 1U, 1U, 3U);
        mo_emit_sect64(&cmds, "__debug_abbrev", "__DWARF", VM_BASE + da_off, (uint64_t)dbg_abbrev.len, (uint32_t)da_off, 0U, 0x02000000U);
        mo_emit_sect64(&cmds, "__debug_info", "__DWARF", VM_BASE + di_off, (uint64_t)dbg_info.len, (uint32_t)di_off, 0U, 0x02000000U);
        mo_emit_sect64(&cmds, "__debug_line", "__DWARF", VM_BASE + dl_off, (uint64_t)dbg_line.len, (uint32_t)dl_off, 0U, 0x02000000U);
    }

    mo_emit_seg64(&cmds, "__LINKEDIT", link_va, link_vm_sz, link_off, link_file_sz, 1U, 1U, 0U);

    /* LC_SYMTAB (24 bytes) */
    nxb_u32(&cmds, 0x02U);
    nxb_u32(&cmds, 24U);
    nxb_u32(&cmds, (uint32_t)sym_off);
    nxb_u32(&cmds, nsyms);
    nxb_u32(&cmds, (uint32_t)str_off);
    nxb_u32(&cmds, (uint32_t)strtab.len);

    /* LC_LOAD_DYLINKER (32 bytes aligned) */
    nxb_u32(&cmds, 0x0EU);
    nxb_u32(&cmds, 32U);
    nxb_u32(&cmds, 12U);
    nxb_bytes(&cmds, "/usr/lib/dyld", 14);
    nxb_zeros(&cmds, 32 - 12 - 14);

    /* LC_MAIN (24 bytes) */
    nxb_u32(&cmds, 0x80000028U);
    nxb_u32(&cmds, 24U);
    nxb_u64(&cmds, TEXT_OFF);
    nxb_u64( &cmds, 0ULL);

    /* LC_LOAD_DYLIB (56 bytes aligned) */
    nxb_u32(&cmds, 0x0CU);
    nxb_u32(&cmds, 56U);
    nxb_u32(&cmds, 24U);
    nxb_u32(&cmds, 2U);           /* timestamp */
    nxb_u32(&cmds, 0x05280000U);  /* current_version */
    nxb_u32(&cmds, 0x00010000U);  /* compatibility_version */
    nxb_bytes(&cmds, "/usr/lib/libSystem.B.dylib", 27);
    nxb_zeros(&cmds, 56 - 24 - 27);

    uint32_t ncmds = debug_info ? 9U : 8U;

    NxBinBuf mo = {0};
    nxb_u32(&mo, 0xFEEDFACFU);                      /* MH_MAGIC_64 */
    nxb_u32(&mo, is_arm64 ? 0x0100000CU : 0x01000007U); /* ARM64 / X86_64 */
    nxb_u32(&mo, is_arm64 ? 0U : 3U);               /* cpusubtype */
    nxb_u32(&mo, 2U);                               /* MH_EXECUTE */
    nxb_u32(&mo, ncmds);
    nxb_u32(&mo, (uint32_t)cmds.len);
    nxb_u32(&mo, 0x00000085U);                      /* MH_NOUNDEFS | MH_DYLDLINK | MH_TWOLEVEL */
    nxb_u32(&mo, 0U);                               /* reserved */

    nxb_bytes(&mo, cmds.data, cmds.len);
    nxb_align(&mo, (size_t)PG);                     /* -> TEXT_OFF */
    nxb_bytes(&mo, img.code.data, img.code.len);
    nxb_bytes(&mo, img.rodata.data, img.rodata.len);
    nxb_align(&mo, (size_t)PG);                     /* -> data_off */
    nxb_bytes(&mo, img.data.data, img.data.len);
    nxb_align(&mo, (size_t)PG);                     /* -> dwarf_off or link_off */
    if (debug_info) {
        nxb_bytes(&mo, dbg_abbrev.data, dbg_abbrev.len);
        nxb_bytes(&mo, dbg_info.data, dbg_info.len);
        nxb_bytes(&mo, dbg_line.data, dbg_line.len);
        nxb_align(&mo, (size_t)PG);                 /* -> link_off */
    }
    nxb_bytes(&mo, symtab.data, symtab.len);
    nxb_bytes(&mo, strtab.data, strtab.len);

    FILE *f = fopen(out_path, "wb");
    if (!f) { perror(out_path); }
    int wrc = 1;
    if (f) {
        wrc = (fwrite(mo.data, 1, mo.len, f) == mo.len) ? 0 : 1;
        fclose(f);
    }

    free(cmds.data); free(symtab.data); free(strtab.data);
    free(dbg_abbrev.data); free(dbg_info.data); free(dbg_line.data);
    free(mo.data);
    nx_mach_raw_free(&img);
    return wrc;
}
