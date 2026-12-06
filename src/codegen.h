#ifndef NEXUS_CODEGEN_H
#define NEXUS_CODEGEN_H

#include "ir.h"
#include "dbg_emit.h"

int nx_emit_c_stream(const IrModule *im, FILE *out, bool freestanding);
int nx_emit_c_file(const IrModule *im, const char *out_path, bool freestanding);
int nx_emit_llvm_stream(const IrModule *im, FILE *out);
int nx_emit_llvm_file(const IrModule *im, const char *out_path);
int nx_emit_wasm_file(const IrModule *im, const char *out_path);
int nx_emit_wasm_html_file(const IrModule *im, const char *out_path);
int nx_emit_x64_pe_file(const IrModule *im, const char *out_path);
int nx_emit_x64_pe_file_ex(const IrModule *im, const char *out_path, bool debug_info);
int nx_emit_elf64_file(const IrModule *im, const char *out_path);
int nx_emit_elf64_file_ex(const IrModule *im, const char *out_path, bool debug_info);
int nx_emit_arm64_elf_file(const IrModule *im, const char *out_path);
int nx_emit_arm64_elf_file_ex(const IrModule *im, const char *out_path, bool debug_info);
int nx_emit_macho_file(const IrModule *im, const char *out_path, bool is_arm64, bool debug_info);
int nx_codegen_x64_sysv(const IrModule *im, bool is_darwin, NxMachRawImg *out);
int nx_codegen_a64_sysv(const IrModule *im, bool is_darwin, NxMachRawImg *out);
int nx_transpile_easy_file(const char *nxs_path, const char *out_nx_path);
int nx_build_exe(const IrModule *im, const char *out_path, bool freestanding, bool debug_info);
int nx_build_exe_ex(const IrModule *im, const char *out_path, bool freestanding,
                    NxBuildMode mode, bool lto, bool no_cache, bool *out_cache_hit);

#endif