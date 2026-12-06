#ifndef NEXUS_DBG_EMIT_H
#define NEXUS_DBG_EMIT_H

#include "ir.h"

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} NxBinBuf;

typedef struct {
    uint64_t code_off;
    int line;
} NxDbgLine;

typedef struct {
    const char *name;
    uint64_t code_off;
    uint64_t code_size;
} NxDbgFunc;

typedef struct {
    NxDbgLine *items;
    size_t count;
    size_t cap;
} NxDbgLineVec;

typedef enum {
    NX_MREL_FN = 0,
    NX_MREL_STR = 1,
    NX_MREL_GLOB = 2,
    NX_MREL_A64_BL_FN = 3,
    NX_MREL_A64_ADRP_FN = 4,
    NX_MREL_A64_ADRP_STR = 5,
    NX_MREL_A64_ADRP_GLOB = 6
} NxMachRelKind;

typedef struct {
    size_t patch_off;
    NxMachRelKind kind;
    size_t index;
    uint32_t rd;
} NxMachReloc;

typedef struct {
    NxBinBuf code;
    NxBinBuf rodata;
    NxBinBuf data;
    size_t *fn_offs;
    size_t fn_count;
    size_t *str_offs;
    size_t *glob_offs;
    NxMachReloc *rels;
    size_t rel_cnt;
    size_t rel_cap;
    NxDbgFunc *dbg_funcs;
    size_t dbg_func_cnt;
    NxDbgLineVec dbg_lines;
} NxMachRawImg;

void nxb_reserve(NxBinBuf *b, size_t extra);
void nxb_u8(NxBinBuf *b, uint8_t v);
void nxb_u16(NxBinBuf *b, uint16_t v);
void nxb_u32(NxBinBuf *b, uint32_t v);
void nxb_u64(NxBinBuf *b, uint64_t v);
void nxb_bytes(NxBinBuf *b, const void *p, size_t n);
void nxb_zeros(NxBinBuf *b, size_t n);
void nxb_align(NxBinBuf *b, size_t align);
void nxb_patch_u32(NxBinBuf *b, size_t off, uint32_t v);
void nxb_patch_i32(NxBinBuf *b, size_t off, int32_t v);
void nxb_patch_u64(NxBinBuf *b, size_t off, uint64_t v);
void nxb_uleb128(NxBinBuf *b, uint64_t v);
void nxb_sleb128(NxBinBuf *b, int64_t v);
size_t nxb_align_up(size_t v, size_t align);

void nx_dbg_push_line(NxDbgLineVec *v, uint64_t code_off, int line);
void nx_mach_raw_free(NxMachRawImg *img);

void nx_build_dwarf4(const char *src_path, uint64_t text_va, uint64_t text_size,
                     const NxDbgLine *lines, size_t line_cnt,
                     const NxDbgFunc *funcs, size_t func_cnt,
                     uint8_t min_insn_len,
                     NxBinBuf *out_abbrev, NxBinBuf *out_info, NxBinBuf *out_line);

int nx_write_elf64_file(const IrModule *im, NxMachRawImg *img, uint16_t e_machine,
                        const char *out_path, bool debug_info);

#endif
