#include "dbg_emit.h"

void nxb_reserve(NxBinBuf *b, size_t extra) {
    while (b->len + extra > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 1024;
        b->data = (uint8_t *)nx_realloc(b->data, b->cap);
    }
}

void nxb_u8(NxBinBuf *b, uint8_t v) { nxb_reserve(b, 1); b->data[b->len++] = v; }

void nxb_u16(NxBinBuf *b, uint16_t v) {
    nxb_u8(b, (uint8_t)(v & 0xFFU));
    nxb_u8(b, (uint8_t)((v >> 8) & 0xFFU));
}

void nxb_u32(NxBinBuf *b, uint32_t v) {
    nxb_u8(b, (uint8_t)(v & 0xFFU));
    nxb_u8(b, (uint8_t)((v >> 8) & 0xFFU));
    nxb_u8(b, (uint8_t)((v >> 16) & 0xFFU));
    nxb_u8(b, (uint8_t)((v >> 24) & 0xFFU));
}

void nxb_u64(NxBinBuf *b, uint64_t v) {
    nxb_u32(b, (uint32_t)(v & 0xFFFFFFFFULL));
    nxb_u32(b, (uint32_t)(v >> 32));
}

void nxb_bytes(NxBinBuf *b, const void *p, size_t n) {
    if (!n) return;
    nxb_reserve(b, n);
    memcpy(b->data + b->len, p, n);
    b->len += n;
}

void nxb_zeros(NxBinBuf *b, size_t n) {
    if (!n) return;
    nxb_reserve(b, n);
    memset(b->data + b->len, 0, n);
    b->len += n;
}

void nxb_align(NxBinBuf *b, size_t align) {
    size_t rem = b->len % align;
    if (rem) nxb_zeros(b, align - rem);
}

void nxb_patch_u32(NxBinBuf *b, size_t off, uint32_t v) {
    b->data[off + 0] = (uint8_t)(v & 0xFFU);
    b->data[off + 1] = (uint8_t)((v >> 8) & 0xFFU);
    b->data[off + 2] = (uint8_t)((v >> 16) & 0xFFU);
    b->data[off + 3] = (uint8_t)((v >> 24) & 0xFFU);
}

void nxb_patch_i32(NxBinBuf *b, size_t off, int32_t v) {
    nxb_patch_u32(b, off, (uint32_t)v);
}

void nxb_patch_u64(NxBinBuf *b, size_t off, uint64_t v) {
    nxb_patch_u32(b, off, (uint32_t)(v & 0xFFFFFFFFULL));
    nxb_patch_u32(b, off + 4, (uint32_t)(v >> 32));
}

void nxb_uleb128(NxBinBuf *b, uint64_t v) {
    do {
        uint8_t byte = (uint8_t)(v & 0x7FULL);
        v >>= 7;
        if (v != 0) byte |= 0x80U;
        nxb_u8(b, byte);
    } while (v != 0);
}

void nxb_sleb128(NxBinBuf *b, int64_t v) {
    bool more = true;
    while (more) {
        uint8_t byte = (uint8_t)(v & 0x7FULL);
        v >>= 7;
        bool sign = (byte & 0x40U) != 0;
        if ((v == 0 && !sign) || (v == -1 && sign)) more = false;
        else byte |= 0x80U;
        nxb_u8(b, byte);
    }
}

size_t nxb_align_up(size_t v, size_t align) {
    return (v + align - 1) & ~(align - 1);
}

void nx_dbg_push_line(NxDbgLineVec *v, uint64_t code_off, int line) {
    if (line <= 0) return;
    if (v->count > 0) {
        NxDbgLine *last = &v->items[v->count - 1];
        if (last->line == line) return;
        if (last->code_off == code_off) {
            last->line = line;
            return;
        }
    }
    if (v->count == v->cap) {
        v->cap = v->cap ? v->cap * 2 : 128;
        v->items = (NxDbgLine *)nx_realloc(v->items, v->cap * sizeof(NxDbgLine));
    }
    v->items[v->count++] = (NxDbgLine){ code_off, line };
}

void nx_mach_raw_free(NxMachRawImg *img) {
    free(img->code.data);
    free(img->rodata.data);
    free(img->data.data);
    free(img->fn_offs);
    free(img->str_offs);
    free(img->glob_offs);
    free(img->rels);
    free(img->dbg_funcs);
    free(img->dbg_lines.items);
    memset(img, 0, sizeof(*img));
}

static const char *dbg_basename(const char *p) {
    if (!p || !p[0]) return "module.nx";
    const char *s1 = strrchr(p, '/');
    const char *s2 = strrchr(p, '\\');
    const char *s = s1 > s2 ? s1 : s2;
    return s ? s + 1 : p;
}

void nx_build_dwarf4(const char *src_path, uint64_t text_va, uint64_t text_size,
                     const NxDbgLine *lines, size_t line_cnt,
                     const NxDbgFunc *funcs, size_t func_cnt,
                     uint8_t min_insn_len,
                     NxBinBuf *out_abbrev, NxBinBuf *out_info, NxBinBuf *out_line) {
    if (min_insn_len == 0) min_insn_len = 1;
    const char *base = dbg_basename(src_path);

    /* 1. .debug_abbrev (DWARF-4) */
    /* Abbrev 1: DW_TAG_compile_unit (0x11), DW_CHILDREN_yes (1) */
    nxb_uleb128(out_abbrev, 1);
    nxb_uleb128(out_abbrev, 0x11);
    nxb_u8(out_abbrev, 1);
    nxb_uleb128(out_abbrev, 0x25); nxb_uleb128(out_abbrev, 0x08); /* DW_AT_producer, DW_FORM_string */
    nxb_uleb128(out_abbrev, 0x13); nxb_uleb128(out_abbrev, 0x05); /* DW_AT_language, DW_FORM_data2 */
    nxb_uleb128(out_abbrev, 0x03); nxb_uleb128(out_abbrev, 0x08); /* DW_AT_name, DW_FORM_string */
    nxb_uleb128(out_abbrev, 0x11); nxb_uleb128(out_abbrev, 0x01); /* DW_AT_low_pc, DW_FORM_addr */
    nxb_uleb128(out_abbrev, 0x12); nxb_uleb128(out_abbrev, 0x07); /* DW_AT_high_pc, DW_FORM_data8 (DWARF4 len) */
    nxb_uleb128(out_abbrev, 0x10); nxb_uleb128(out_abbrev, 0x17); /* DW_AT_stmt_list, DW_FORM_sec_offset */
    nxb_u8(out_abbrev, 0); nxb_u8(out_abbrev, 0);

    /* Abbrev 2: DW_TAG_subprogram (0x2E), DW_CHILDREN_no (0) */
    nxb_uleb128(out_abbrev, 2);
    nxb_uleb128(out_abbrev, 0x2E);
    nxb_u8(out_abbrev, 0);
    nxb_uleb128(out_abbrev, 0x03); nxb_uleb128(out_abbrev, 0x08); /* DW_AT_name, DW_FORM_string */
    nxb_uleb128(out_abbrev, 0x11); nxb_uleb128(out_abbrev, 0x01); /* DW_AT_low_pc, DW_FORM_addr */
    nxb_uleb128(out_abbrev, 0x12); nxb_uleb128(out_abbrev, 0x07); /* DW_AT_high_pc, DW_FORM_data8 */
    nxb_u8(out_abbrev, 0); nxb_u8(out_abbrev, 0);
    nxb_u8(out_abbrev, 0);

    /* 2. .debug_info (DWARF-4 CU + Subprograms) */
    size_t info_len_off = out_info->len;
    nxb_u32(out_info, 0);             /* unit_length placeholder */
    nxb_u16(out_info, 4);             /* DWARF version 4 */
    nxb_u32(out_info, 0);             /* debug_abbrev_offset */
    nxb_u8(out_info, 8);              /* address_size = 8 */

    nxb_uleb128(out_info, 1);         /* Abbrev 1 (Compile Unit) */
    nxb_bytes(out_info, "nexusc 10.1.0", 14);
    nxb_u16(out_info, 0x000C);        /* DW_LANG_C99 */
    nxb_bytes(out_info, base, strlen(base) + 1);
    nxb_u64(out_info, text_va);
    nxb_u64(out_info, text_size);
    nxb_u32(out_info, 0);             /* stmt_list offset 0 */

    for (size_t i = 0; i < func_cnt; i++) {
        const char *fnm = funcs[i].name ? funcs[i].name : "fn";
        nxb_uleb128(out_info, 2);
        nxb_bytes(out_info, fnm, strlen(fnm) + 1);
        nxb_u64(out_info, text_va + funcs[i].code_off);
        nxb_u64(out_info, funcs[i].code_size ? funcs[i].code_size : 1);
    }
    nxb_u8(out_info, 0);              /* End children of CU */
    nxb_patch_u32(out_info, info_len_off, (uint32_t)(out_info->len - info_len_off - 4));

    /* 3. .debug_line (DWARF-4 Line Number Program) */
    size_t line_len_off = out_line->len;
    nxb_u32(out_line, 0);             /* unit_length */
    nxb_u16(out_line, 4);             /* version = 4 */
    size_t hdr_len_off = out_line->len;
    nxb_u32(out_line, 0);             /* header_length */
    size_t hdr_body_start = out_line->len;

    nxb_u8(out_line, min_insn_len);   /* minimum_instruction_length */
    nxb_u8(out_line, 1);              /* maximum_operations_per_instruction (DWARF4) */
    nxb_u8(out_line, 1);              /* default_is_stmt */
    nxb_u8(out_line, (uint8_t)(int8_t)-5); /* line_base */
    nxb_u8(out_line, 14);             /* line_range */
    nxb_u8(out_line, 13);             /* opcode_base */
    static const uint8_t std_op_lens[12] = {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1};
    nxb_bytes(out_line, std_op_lens, sizeof(std_op_lens));
    nxb_u8(out_line, 0);              /* include_directories terminator */
    nxb_bytes(out_line, base, strlen(base) + 1); /* file_names[1] */
    nxb_uleb128(out_line, 0);         /* dir index */
    nxb_uleb128(out_line, 0);         /* mtime */
    nxb_uleb128(out_line, 0);         /* file size */
    nxb_u8(out_line, 0);              /* file_names terminator */

    nxb_patch_u32(out_line, hdr_len_off, (uint32_t)(out_line->len - hdr_body_start));

    uint64_t start_va = (line_cnt > 0) ? (text_va + lines[0].code_off) : text_va;
    /* DW_LNE_set_address (ext op = 2, len = 1 + 8) */
    nxb_u8(out_line, 0);
    nxb_uleb128(out_line, 9);
    nxb_u8(out_line, 2);
    nxb_u64(out_line, start_va);

    uint64_t cur_va = start_va;
    int64_t cur_line = 1;
    for (size_t i = 0; i < line_cnt; i++) {
        uint64_t va = text_va + lines[i].code_off;
        if (va < cur_va) continue;
        uint64_t delta_pc = (va - cur_va) / min_insn_len;
        int64_t delta_ln = (int64_t)lines[i].line - cur_line;
        if (delta_pc == 0 && delta_ln == 0 && i > 0) continue;
        if (delta_pc > 0) {
            nxb_u8(out_line, 2);      /* DW_LNS_advance_pc */
            nxb_uleb128(out_line, delta_pc);
            cur_va += delta_pc * min_insn_len;
        }
        if (delta_ln != 0) {
            nxb_u8(out_line, 3);      /* DW_LNS_advance_line */
            nxb_sleb128(out_line, delta_ln);
            cur_line += delta_ln;
        }
        nxb_u8(out_line, 1);          /* DW_LNS_copy */
    }
    if (line_cnt == 0) nxb_u8(out_line, 1);

    uint64_t end_va = text_va + (text_size ? text_size : min_insn_len);
    if (end_va > cur_va) {
        uint64_t delta_pc = (end_va - cur_va) / min_insn_len;
        if (delta_pc > 0) {
            nxb_u8(out_line, 2);
            nxb_uleb128(out_line, delta_pc);
        }
    }
    nxb_u8(out_line, 0); nxb_uleb128(out_line, 1); nxb_u8(out_line, 1); /* DW_LNE_end_sequence */
    nxb_patch_u32(out_line, line_len_off, (uint32_t)(out_line->len - line_len_off - 4));
}

static void add_elf_shdr(NxBinBuf *b, uint32_t name_off, uint32_t type, uint64_t flags,
                         uint64_t addr, uint64_t off, uint64_t size,
                         uint32_t link, uint32_t info, uint64_t align, uint64_t entsize) {
    nxb_u32(b, name_off);
    nxb_u32(b, type);
    nxb_u64(b, flags);
    nxb_u64(b, addr);
    nxb_u64(b, off);
    nxb_u64(b, size);
    nxb_u32(b, link);
    nxb_u32(b, info);
    nxb_u64(b, align);
    nxb_u64(b, entsize);
}

static uint32_t strtab_add(NxBinBuf *st, const char *s) {
    uint32_t off = (uint32_t)st->len;
    nxb_bytes(st, s, strlen(s) + 1);
    return off;
}

int nx_write_elf64_file(const IrModule *im, NxMachRawImg *img, uint16_t e_machine,
                        const char *out_path, bool debug_info) {
    const uint64_t BASE_VA = 0x400000ULL;
    const uint64_t TEXT_OFF = 0x1000ULL;
    const uint64_t TEXT_VA  = BASE_VA + TEXT_OFF;

    uint64_t raw_code_size = (uint64_t)img->code.len;
    nxb_align(&img->code, 16);
    uint64_t ro_in_text = (uint64_t)img->code.len;
    uint64_t ro_off = TEXT_OFF + ro_in_text;
    uint64_t ro_va = TEXT_VA + ro_in_text;
    uint64_t rx_size = ro_in_text + (uint64_t)img->rodata.len;

    uint64_t data_off = (uint64_t)nxb_align_up((size_t)(TEXT_OFF + rx_size), 0x1000);
    uint64_t data_va  = BASE_VA + data_off;

    /* Patch relocations in img->code using final ELF64 virtual addresses */
    for (size_t i = 0; i < img->rel_cnt; i++) {
        const NxMachReloc *r = &img->rels[i];
        if (r->kind == NX_MREL_FN || r->kind == NX_MREL_STR || r->kind == NX_MREL_GLOB) {
            uint64_t tgt_va = 0;
            if (r->kind == NX_MREL_FN)        tgt_va = TEXT_VA + img->fn_offs[r->index];
            else if (r->kind == NX_MREL_STR)  tgt_va = ro_va + img->str_offs[r->index];
            else                              tgt_va = data_va + img->glob_offs[r->index];
            uint64_t next_rip = TEXT_VA + r->patch_off + 4;
            nxb_patch_i32(&img->code, r->patch_off, (int32_t)((int64_t)tgt_va - (int64_t)next_rip));
        } else {
            uint64_t pc = TEXT_VA + r->patch_off;
            uint64_t tgt = 0;
            if (r->kind == NX_MREL_A64_BL_FN || r->kind == NX_MREL_A64_ADRP_FN) tgt = TEXT_VA + img->fn_offs[r->index];
            else if (r->kind == NX_MREL_A64_ADRP_STR) tgt = ro_va + img->str_offs[r->index];
            else tgt = data_va + img->glob_offs[r->index];
            if (r->kind == NX_MREL_A64_BL_FN) {
                int64_t di = ((int64_t)tgt - (int64_t)pc) / 4;
                nxb_patch_u32(&img->code, r->patch_off, 0x94000000U | (uint32_t)(di & 0x03FFFFFF));
            } else {
                int64_t pd = ((int64_t)(tgt & ~0xFFFULL) - (int64_t)(pc & ~0xFFFULL)) >> 12;
                uint32_t immlo = (uint32_t)(pd & 3);
                uint32_t immhi = (uint32_t)((pd >> 2) & 0x7FFFF);
                uint32_t rd = r->rd;
                nxb_patch_u32(&img->code, r->patch_off, 0x90000000U | (immlo << 29) | (immhi << 5) | rd);
                nxb_patch_u32(&img->code, r->patch_off + 4, 0x91000000U | ((uint32_t)(tgt & 0xFFFU) << 10) | (rd << 5) | rd);
            }
        }
    }

    /* Build .strtab & .symtab (always emit symbols cleanly after PT_LOAD) */
    NxBinBuf strtab = {0}, symtab = {0};
    nxb_u8(&strtab, 0);
    nxb_zeros(&symtab, 24); /* STN_UNDEF */
    for (size_t i = 0; i < img->dbg_func_cnt; i++) {
        uint32_t nm = strtab_add(&strtab, img->dbg_funcs[i].name ? img->dbg_funcs[i].name : "fn");
        nxb_u32(&symtab, nm);
        nxb_u8(&symtab, 0x12); /* STB_GLOBAL | STT_FUNC */
        nxb_u8(&symtab, 0);
        nxb_u16(&symtab, 1);   /* .text section index */
        nxb_u64(&symtab, TEXT_VA + img->dbg_funcs[i].code_off);
        nxb_u64(&symtab, img->dbg_funcs[i].code_size);
    }

    /* Optional DWARF-4 debug sections */
    NxBinBuf dbg_abbrev = {0}, dbg_info = {0}, dbg_line = {0};
    if (debug_info) {
        nx_build_dwarf4(im->filename, TEXT_VA, raw_code_size,
                        img->dbg_lines.items, img->dbg_lines.count,
                        img->dbg_funcs, img->dbg_func_cnt,
                        e_machine == 183 ? 4 : 1,
                        &dbg_abbrev, &dbg_info, &dbg_line);
    }

    NxBinBuf shstrtab = {0};
    nxb_u8(&shstrtab, 0);
    uint32_t sh_text = strtab_add(&shstrtab, ".text");
    uint32_t sh_ro   = strtab_add(&shstrtab, ".rodata");
    uint32_t sh_data = strtab_add(&shstrtab, ".data");
    uint32_t sh_sym  = strtab_add(&shstrtab, ".symtab");
    uint32_t sh_str  = strtab_add(&shstrtab, ".strtab");
    uint32_t sh_da = 0, sh_di = 0, sh_dl = 0;
    if (debug_info) {
        sh_da = strtab_add(&shstrtab, ".debug_abbrev");
        sh_di = strtab_add(&shstrtab, ".debug_info");
        sh_dl = strtab_add(&shstrtab, ".debug_line");
    }
    uint32_t sh_shstr = strtab_add(&shstrtab, ".shstrtab");

    NxBinBuf elf = {0};
    static const uint8_t E_IDENT[16] = { 0x7F,'E','L','F', 2, 1, 1, 0, 0,0,0,0,0,0,0,0 };
    nxb_bytes(&elf, E_IDENT, 16);
    nxb_u16(&elf, 2);             /* ET_EXEC */
    nxb_u16(&elf, e_machine);     /* EM_X86_64 (62) or EM_AARCH64 (183) */
    nxb_u32(&elf, 1);             /* EV_CURRENT */
    nxb_u64(&elf, TEXT_VA);       /* e_entry */
    nxb_u64(&elf, 64);            /* e_phoff */
    size_t shoff_patch = elf.len;
    nxb_u64(&elf, 0);             /* e_shoff placeholder */
    nxb_u32(&elf, 0);             /* e_flags */
    nxb_u16(&elf, 64);            /* e_ehsize */
    nxb_u16(&elf, 56);            /* e_phentsize */
    nxb_u16(&elf, 2);             /* e_phnum */
    nxb_u16(&elf, 64);            /* e_shentsize */
    uint16_t e_shnum = debug_info ? 10 : 7;
    uint16_t e_shstrndx = (uint16_t)(e_shnum - 1);
    nxb_u16(&elf, e_shnum);       /* e_shnum */
    nxb_u16(&elf, e_shstrndx);    /* e_shstrndx */

    /* PHDR 0: RX (.text + .rodata) */
    nxb_u32(&elf, 1); nxb_u32(&elf, 5);
    nxb_u64(&elf, TEXT_OFF); nxb_u64(&elf, TEXT_VA); nxb_u64(&elf, TEXT_VA);
    nxb_u64(&elf, rx_size); nxb_u64(&elf, rx_size); nxb_u64(&elf, 0x1000);

    /* PHDR 1: RW (.data) */
    nxb_u32(&elf, 1); nxb_u32(&elf, 6);
    nxb_u64(&elf, data_off); nxb_u64(&elf, data_va); nxb_u64(&elf, data_va);
    nxb_u64(&elf, (uint64_t)img->data.len); nxb_u64(&elf, (uint64_t)img->data.len); nxb_u64(&elf, 0x1000);

    nxb_align(&elf, 0x1000);
    nxb_bytes(&elf, img->code.data, img->code.len);
    nxb_bytes(&elf, img->rodata.data, img->rodata.len);
    nxb_align(&elf, 0x1000);
    nxb_bytes(&elf, img->data.data, img->data.len);

    nxb_align(&elf, 8);
    uint64_t sym_off = (uint64_t)elf.len;
    nxb_bytes(&elf, symtab.data, symtab.len);

    uint64_t str_off = (uint64_t)elf.len;
    nxb_bytes(&elf, strtab.data, strtab.len);

    uint64_t da_off = 0, di_off = 0, dl_off = 0;
    if (debug_info) {
        da_off = (uint64_t)elf.len; nxb_bytes(&elf, dbg_abbrev.data, dbg_abbrev.len);
        di_off = (uint64_t)elf.len; nxb_bytes(&elf, dbg_info.data, dbg_info.len);
        dl_off = (uint64_t)elf.len; nxb_bytes(&elf, dbg_line.data, dbg_line.len);
    }

    uint64_t shstr_off = (uint64_t)elf.len;
    nxb_bytes(&elf, shstrtab.data, shstrtab.len);

    nxb_align(&elf, 8);
    uint64_t shoff = (uint64_t)elf.len;
    nxb_patch_u64(&elf, shoff_patch, shoff);

    /* 0: NULL */
    add_elf_shdr(&elf, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    /* 1: .text */
    add_elf_shdr(&elf, sh_text, 1, 6, TEXT_VA, TEXT_OFF, raw_code_size, 0, 0, 16, 0);
    /* 2: .rodata */
    add_elf_shdr(&elf, sh_ro, 1, 2, ro_va, ro_off, (uint64_t)img->rodata.len, 0, 0, 4, 0);
    /* 3: .data */
    add_elf_shdr(&elf, sh_data, 1, 3, data_va, data_off, (uint64_t)img->data.len, 0, 0, 8, 0);
    /* 4: .symtab (link=5 .strtab, info=1 first global) */
    add_elf_shdr(&elf, sh_sym, 2, 0, 0, sym_off, (uint64_t)symtab.len, 5, 1, 8, 24);
    /* 5: .strtab */
    add_elf_shdr(&elf, sh_str, 3, 0, 0, str_off, (uint64_t)strtab.len, 0, 0, 1, 0);
    if (debug_info) {
        add_elf_shdr(&elf, sh_da, 1, 0, 0, da_off, (uint64_t)dbg_abbrev.len, 0, 0, 1, 0);
        add_elf_shdr(&elf, sh_di, 1, 0, 0, di_off, (uint64_t)dbg_info.len, 0, 0, 1, 0);
        add_elf_shdr(&elf, sh_dl, 1, 0, 0, dl_off, (uint64_t)dbg_line.len, 0, 0, 1, 0);
    }
    add_elf_shdr(&elf, sh_shstr, 3, 0, 0, shstr_off, (uint64_t)shstrtab.len, 0, 0, 1, 0);

    FILE *f = fopen(out_path, "wb");
    if (!f) { perror(out_path); }
    int rc = 1;
    if (f) {
        rc = (fwrite(elf.data, 1, elf.len, f) == elf.len) ? 0 : 1;
        fclose(f);
    }

    free(strtab.data); free(symtab.data);
    free(dbg_abbrev.data); free(dbg_info.data); free(dbg_line.data);
    free(shstrtab.data); free(elf.data);
    return rc;
}
