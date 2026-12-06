#include "codegen.h"
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <process.h>
#define nx_main_pid() ((unsigned long)_getpid())
#else
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#define nx_main_pid() ((unsigned long)getpid())
#endif

static void usage(void) {
    printf("NEXUS Compiler (nexusc) v10.1.0 -- Universal Systems Language Toolchain\n"
           "Usage:\n"
           "  nexusc init <project_name>                         Scaffold a new NEXUS project\n"
           "  nexusc build [file.nx] [--target native|x64|linux-x64|arm64|macho-x64|macho-arm64|wasm|wasm-web|c|llvm]\n"
           "               [--mode perf|size|debug|lowpower] [--lto] [--no-cache] [-o out] [--freestanding] [-g]\n"
           "  nexusc run [file.nx]                               Compile (cached) and execute natively\n"
           "  nexusc test [file.nx | tests_dir]                  Build and run *_test.nx test suite\n"
           "  nexusc fmt <file.nx>                               Format NEXUS source file in-place\n"
           "  nexusc repl                                        Start interactive compiled REPL\n"
           "  nexusc pkg <init|add <name>|list>                  NEXUS Package Manager\n"
           "  nexusc docs [out.html]                             Generate HTML stdlib documentation\n"
           "  nexusc deploy <file.nx> [out_dir]                  Bundle Zero-GCC x64 release package\n"
           "  nexusc studio [port]                               Launch NEXUS Studio Browser IDE\n"
           "  nexusc bench <file.nx|.nxs> [runs]                 Profile compile speed, IR size & runtime\n"
           "  nexusc --verify-ir <file.nx>                       Run static IR verifier pass\n"
           "  nexusc --emit-nx <file.nxs>                        Inspect generated NEXUS code from Simple/App syntax\n"
           "  nexusc --emit-c <file.nx>                          Emit lowered C11 from NX-IR\n"
           "  nexusc --emit-llvm <file.nx>                       Emit standard LLVM IR (.ll)\n"
           "  nexusc --ir <file.nx> | --ir-raw <file.nx>         Dump optimized / raw NX-IR\n"
           "  nexusc --check <file.nx>                           Type-check & verify C ABI layouts\n"
           "  nexusc --ast <file.nx> | --tokens <file.nx>        Dump AST or tokens\n"
           "  nexusc --version                                   Show compiler version\n");
}

static bool file_exists(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static void make_dir(const char *path) {
#ifdef _WIN32
    (void)_mkdir(path);
#else
    (void)mkdir(path, 0755);
#endif
}

static bool write_text_file(const char *path, const char *content) {
    FILE *f = fopen(path, "wb");
    if (!f) { perror(path); return false; }
    fputs(content, f);
    fclose(f);
    return true;
}

static bool ends_with(const char *s, const char *suf) {
    size_t sl = strlen(s), sufl = strlen(suf);
    return sl >= sufl && strcmp(s + sl - sufl, suf) == 0;
}

static NxBuildMode parse_build_mode(const char *s) {
    if (!s) return NX_MODE_PERF;
    if (strcmp(s, "size") == 0) return NX_MODE_SIZE;
    if (strcmp(s, "debug") == 0) return NX_MODE_DEBUG;
    if (strcmp(s, "lowpower") == 0) return NX_MODE_LOWPOWER;
    return NX_MODE_PERF;
}

static const char *build_mode_label(NxBuildMode m, bool lto) {
    switch (m) {
        case NX_MODE_SIZE:     return "size-optimized (-Os -s --gc-sections)";
        case NX_MODE_LOWPOWER: return "low-power (-Os -s -fno-unroll-loops)";
        case NX_MODE_DEBUG:    return "debug (-g -O0)";
        case NX_MODE_PERF:
        default:               return lto ? "native -O3 -flto binary" : "native -O3 binary";
    }
}

typedef struct {
    char name[128];
    char entry[256];
    char target[32];
    char mode[32];
    char out[256];
    bool freestanding;
} NexusConfig;

static void trim_ws(char *s) {
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\r' || s[len - 1] == '\n' || s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

static void strip_quotes(char *s) {
    size_t len = strlen(s);
    if (len >= 2 && s[0] == '"' && s[len - 1] == '"') {
        s[len - 1] = '\0';
        memmove(s, s + 1, len - 1);
    }
}

static bool load_nexus_toml(NexusConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->entry, sizeof(cfg->entry), "src/main.nx");
    snprintf(cfg->target, sizeof(cfg->target), "native");
    snprintf(cfg->mode, sizeof(cfg->mode), "perf");
    FILE *f = fopen("nexus.toml", "rb");
    if (!f) return false;

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char key[128], val[256];
        snprintf(key, sizeof(key), "%.120s", line);
        snprintf(val, sizeof(val), "%.250s", eq + 1);
        trim_ws(key);
        trim_ws(val);
        strip_quotes(val);
        if (strcmp(key, "name") == 0) snprintf(cfg->name, sizeof(cfg->name), "%.120s", val);
        else if (strcmp(key, "entry") == 0) snprintf(cfg->entry, sizeof(cfg->entry), "%.250s", val);
        else if (strcmp(key, "target") == 0) snprintf(cfg->target, sizeof(cfg->target), "%.30s", val);
        else if (strcmp(key, "mode") == 0) snprintf(cfg->mode, sizeof(cfg->mode), "%.30s", val);
        else if (strcmp(key, "out") == 0) snprintf(cfg->out, sizeof(cfg->out), "%.250s", val);
        else if (strcmp(key, "freestanding") == 0) cfg->freestanding = (strcmp(val, "true") == 0);
    }
    fclose(f);
    return true;
}

static int cmd_fmt(const char *path) {
    char *src = nx_read_file(path);
    size_t out_cap = strlen(src) * 2 + 256;
    char *out = (char *)nx_alloc(out_cap);
    size_t out_len = 0;

    int indent = 0;
    bool in_raw_str = false;
    int blank_run = 0;

    const char *p = src;
    while (*p) {
        const char *ls = p;
        while (*p && *p != '\n') p++;
        const char *le = p;
        if (*p == '\n') p++;
        if (le > ls && le[-1] == '\r') le--;

        if (in_raw_str) {
            size_t n = (size_t)(le - ls);
            while (out_len + n + 4 >= out_cap) { out_cap *= 2; out = (char *)nx_realloc(out, out_cap); }
            memcpy(out + out_len, ls, n);
            out_len += n;
            out[out_len++] = '\n';
            for (const char *q = ls; q + 1 < le; q++) {
                if (q[0] == '"' && q[1] == '#') { in_raw_str = false; break; }
            }
            blank_run = 0;
            continue;
        }

        while (ls < le && (*ls == ' ' || *ls == '\t')) ls++;
        while (le > ls && (le[-1] == ' ' || le[-1] == '\t')) le--;

        if (ls == le) {
            if (out_len > 0 && blank_run == 0) {
                while (out_len + 2 >= out_cap) { out_cap *= 2; out = (char *)nx_realloc(out, out_cap); }
                out[out_len++] = '\n';
                blank_run = 1;
            }
            continue;
        }
        blank_run = 0;

        int line_indent = indent;
        if (*ls == '}' && line_indent > 0) line_indent--;

        size_t n = (size_t)(le - ls);
        size_t spaces = (size_t)(line_indent * 4);
        while (out_len + spaces + n + 4 >= out_cap) { out_cap *= 2; out = (char *)nx_realloc(out, out_cap); }
        for (size_t s = 0; s < spaces; s++) out[out_len++] = ' ';
        memcpy(out + out_len, ls, n);
        out_len += n;
        out[out_len++] = '\n';

        bool in_str = false, in_chr = false;
        for (const char *q = ls; q < le; q++) {
            if (!in_str && !in_chr && q + 2 < le && q[0] == 'r' && q[1] == '#' && q[2] == '"') {
                in_raw_str = true;
                q += 2;
                while (q + 1 < le) {
                    q++;
                    if (q[0] == '"' && q + 1 < le && q[1] == '#') { in_raw_str = false; q++; break; }
                }
                continue;
            }
            if (!in_str && !in_chr && q + 1 < le && q[0] == '/' && q[1] == '/') break;
            if (!in_chr && *q == '"' && (q == ls || q[-1] != '\\')) { in_str = !in_str; continue; }
            if (!in_str && *q == '\'' && (q == ls || q[-1] != '\\')) { in_chr = !in_chr; continue; }
            if (in_str || in_chr) continue;
            if (*q == '{') indent++;
            else if (*q == '}' && indent > 0) indent--;
        }
    }
    out[out_len] = '\0';

    bool ok = write_text_file(path, out);
    free(out);
    free(src);
    if (ok) printf("[nexusc fmt] Formatted %s\n", path);
    return ok ? 0 : 1;
}

static void buf_append(char **buf, size_t *len, size_t *cap, const char *s) {
    size_t sl = strlen(s);
    while (*len + sl + 2 >= *cap) {
        *cap = *cap ? (*cap * 2) : 1024;
        *buf = (char *)nx_realloc(*buf, *cap);
    }
    memcpy(*buf + *len, s, sl);
    *len += sl;
    (*buf)[*len] = '\0';
}

static bool starts_kw(const char *s, const char *kw) {
    size_t n = strlen(kw);
    return strncmp(s, kw, n) == 0 && (s[n] == ' ' || s[n] == '\t' || s[n] == '<');
}

static int cmd_repl(const char *self_exe) {
    printf("NEXUS v10.1.0 Interactive REPL (type :help, :code, :reset, :quit)\n");
    char *imports = NULL; size_t imp_len = 0, imp_cap = 0;
    char *decls   = NULL; size_t dec_len = 0, dec_cap = 0;
    char *body    = NULL; size_t bod_len = 0, bod_cap = 0;
    buf_append(&imports, &imp_len, &imp_cap, "import \"std/str\"\n");
    buf_append(&decls, &dec_len, &dec_cap, "");
    buf_append(&body, &bod_len, &bod_cap, "");

    char line[1024];
    for (;;) {
        printf("nexus> ");
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin)) break;
        trim_ws(line);
        if (line[0] == '\0') continue;
        if (strcmp(line, ":quit") == 0 || strcmp(line, ":q") == 0) break;
        if (strcmp(line, ":help") == 0) {
            printf("  Commands: :code (show session), :reset (clear), :quit (exit)\n"
                   "  Tip: enter statements, let bindings, fn/struct defs, or unsafe { printf(...) }\n");
            continue;
        }
        if (strcmp(line, ":reset") == 0) {
            imp_len = 0; dec_len = 0; bod_len = 0;
            buf_append(&imports, &imp_len, &imp_cap, "import \"std/str\"\n");
            decls[0] = '\0'; body[0] = '\0';
            printf("  [repl] Session cleared.\n");
            continue;
        }
        if (strcmp(line, ":code") == 0) {
            printf("%s\n%s\nfn main() -> i32 {\n%s    return 0\n}\n", imports, decls, body);
            continue;
        }

        size_t prev_imp = imp_len, prev_dec = dec_len, prev_bod = bod_len;
        if (starts_kw(line, "import")) {
            buf_append(&imports, &imp_len, &imp_cap, line);
            buf_append(&imports, &imp_len, &imp_cap, "\n");
        } else if (starts_kw(line, "fn") || starts_kw(line, "struct") ||
                   starts_kw(line, "enum") || starts_kw(line, "impl") ||
                   starts_kw(line, "const") || starts_kw(line, "extern")) {
            buf_append(&decls, &dec_len, &dec_cap, line);
            buf_append(&decls, &dec_len, &dec_cap, "\n");
        } else {
            buf_append(&body, &bod_len, &bod_cap, "    ");
            buf_append(&body, &bod_len, &bod_cap, line);
            buf_append(&body, &bod_len, &bod_cap, "\n");
        }

        make_dir("build");
        make_dir("build/.nx_tmp");
        char tmp_nx[256];
        snprintf(tmp_nx, sizeof(tmp_nx), "build/.nx_tmp/repl_%lu.nx", nx_main_pid());
        FILE *f = fopen(tmp_nx, "wb");
        if (!f) { perror(tmp_nx); continue; }
        fprintf(f, "%s\n%s\nfn main() -> i32 {\n%s    return 0\n}\n", imports, decls, body);
        fclose(f);

        char cmd[1024];
#ifdef _WIN32
        snprintf(cmd, sizeof(cmd), "\"\"%.700s\" run %s\"", self_exe, tmp_nx);
#else
        snprintf(cmd, sizeof(cmd), "\"%.700s\" run %s", self_exe, tmp_nx);
#endif
        int rc = system(cmd);
        remove(tmp_nx);
        if (rc != 0) {
            imp_len = prev_imp; imports[imp_len] = '\0';
            dec_len = prev_dec; decls[dec_len] = '\0';
            bod_len = prev_bod; body[bod_len] = '\0';
            printf("  [repl] Reverted last line (exit=%d)\n", rc);
        }
    }
    free(imports); free(decls); free(body);
    return 0;
}

static int cmd_pkg(int argc, char **argv) {
    if (argc < 3) {
        printf("Usage: nexusc pkg <init|add <name>|list>\n");
        return 1;
    }
    const char *sub = argv[2];
    if (strcmp(sub, "init") == 0) {
        if (!file_exists("nexus.toml")) {
            write_text_file("nexus.toml",
                "[package]\nname = \"app\"\nversion = \"0.1.0\"\nedition = \"2026\"\nentry = \"src/main.nx\"\n\n[dependencies]\n");
        }
        printf("[nexusc pkg] Package manifest ready (nexus.toml)\n");
        return 0;
    }
    if (strcmp(sub, "add") == 0) {
        if (argc < 4) { fprintf(stderr, "Usage: nexusc pkg add <package_name>\n"); return 1; }
        FILE *f = fopen("nexus.toml", "ab");
        if (!f) { perror("nexus.toml"); return 1; }
        fprintf(f, "%s = \"*\"\n", argv[3]);
        fclose(f);
        printf("[nexusc pkg] Added dependency '%s' to nexus.toml\n", argv[3]);
        return 0;
    }
    if (strcmp(sub, "list") == 0) {
        FILE *f = fopen("nexus.toml", "rb");
        if (!f) { printf("[nexusc pkg] No nexus.toml in current directory\n"); return 0; }
        printf("[nexusc pkg] Manifest (nexus.toml):\n");
        char line[512];
        while (fgets(line, sizeof(line), f)) printf("  %s", line);
        fclose(f);
        return 0;
    }
    fprintf(stderr, "nexusc pkg: unknown subcommand '%s'\n", sub);
    return 1;
}

static int cmd_docs(const char *out_html) {
    const char *dest = out_html ? out_html : "docs/index.html";
    if (!out_html) make_dir("docs");
    FILE *out = fopen(dest, "wb");
    if (!out) { perror(dest); return 1; }
    fprintf(out,
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>NEXUS v10.1.0 Docs</title>"
        "<style>body{background:#0b1120;color:#e2e8f0;font-family:system-ui,sans-serif;max-width:960px;margin:32px auto;padding:0 20px}"
        "h1{color:#38bdf8}h2{color:#7dd3fc;border-bottom:1px solid #1e293b;padding-bottom:6px;margin-top:28px}"
        "pre{background:#0f172a;padding:12px;border-radius:8px;overflow:auto;font-size:13px;color:#cbd5e1}</style></head><body>"
        "<h1>NEXUS v10.1.0 Standard Library Reference</h1>\n");

    int mod_count = 0;
#ifdef _WIN32
    struct _finddata_t fd;
    intptr_t h = _findfirst("std\\*.nx", &fd);
    if (h != -1) {
        do {
            if ((fd.attrib & _A_SUBDIR) != 0) continue;
            char fpath[400];
            snprintf(fpath, sizeof(fpath), "std\\%.260s", fd.name);
            FILE *sf = fopen(fpath, "rb");
            if (!sf) continue;
            mod_count++;
            fprintf(out, "<h2>std/%s</h2><pre>", fd.name);
            char line[512];
            while (fgets(line, sizeof(line), sf)) {
                char tmp[512];
                snprintf(tmp, sizeof(tmp), "%.500s", line);
                trim_ws(tmp);
                if (strncmp(tmp, "//", 2) == 0 || strncmp(tmp, "fn ", 3) == 0 ||
                    strncmp(tmp, "struct ", 7) == 0 || strncmp(tmp, "enum ", 5) == 0 ||
                    strncmp(tmp, "impl ", 5) == 0) {
                    for (const char *q = tmp; *q; q++) {
                        if (*q == '<') fputs("&lt;", out);
                        else if (*q == '>') fputs("&gt;", out);
                        else if (*q == '&') fputs("&amp;", out);
                        else fputc(*q, out);
                    }
                    fputc('\n', out);
                }
            }
            fclose(sf);
            fputs("</pre>\n", out);
        } while (_findnext(h, &fd) == 0);
        _findclose(h);
    }
#endif
    fputs("</body></html>\n", out);
    fclose(out);
    printf("[nexusc docs] Generated %s (%d standard library modules documented)\n", dest, mod_count);
    return 0;
}

static int cmd_deploy(const char *src_path, const char *out_dir) {
    const char *dir = out_dir ? out_dir : "dist";
    make_dir(dir);
    char gen_nx[600];
    const char *eff_src = src_path;
    bool is_nxs = ends_with(src_path, ".nxs");
    if (is_nxs) {
        snprintf(gen_nx, sizeof(gen_nx), "%.540s.gen.nx", src_path);
        if (nx_transpile_easy_file(src_path, gen_nx) != 0) return 1;
        eff_src = gen_nx;
    }
    Module mod = nx_load_module(eff_src);
    nx_monomorphize(&mod);
    nx_lower_tagged_enums(&mod);
    SemaResult sr = nx_sema_check(&mod);
    IrModule im = nx_ir_lower(&mod, &sr);
    nx_ir_optimize(&im);
    nx_ir_optimize_advanced(&im);
    nx_ir_prune_dead_functions(&im);
    if (nx_ir_verify(&im) != 0) { if (is_nxs) remove(gen_nx); return 1; }

    char exe_out[600], man_out[600];
    snprintf(exe_out, sizeof(exe_out), "%.400s/app.exe", dir);
    snprintf(man_out, sizeof(man_out), "%.400s/deploy_manifest.json", dir);
    int rc = nx_emit_x64_pe_file(&im, exe_out);
    if (is_nxs) remove(gen_nx);
    if (rc != 0) return 1;

    char man_body[1024];
    snprintf(man_body, sizeof(man_body),
             "{\"compiler\":\"nexusc 10.1.0\",\"source\":\"%.200s\",\"binary\":\"app.exe\",\"backend\":\"direct-x64-pe-zero-gcc\"}\n",
             src_path);
    write_text_file(man_out, man_body);
    printf("[nexusc deploy] Deployed standalone Zero-GCC release bundle to '%s/' (app.exe + deploy_manifest.json)\n", dir);
    return 0;
}

static int cmd_studio(const char *port) {
    const char *p = port ? port : "7700";
    char cmd[1024];
    if (file_exists("tools/studio/server.js")) {
        snprintf(cmd, sizeof(cmd), "node tools/studio/server.js %.16s", p);
    } else {
        const char *home = getenv("USERPROFILE");
        if (!home) home = getenv("HOME");
        snprintf(cmd, sizeof(cmd), "node \"%.500s/.nexus/studio/server.js\" %.16s", home ? home : ".", p);
    }
    return system(cmd);
}

static size_t count_live_ir_insts(const IrModule *im) {
    size_t n = 0;
    for (size_t f = 0; f < im->func_count; f++) {
        for (size_t b = 0; b < im->funcs[f].block_count; b++) {
            if (im->funcs[f].blocks[b].dead) continue;
            for (size_t i = 0; i < im->funcs[f].blocks[b].count; i++) {
                if (!im->funcs[f].blocks[b].insts[i].dead) n++;
            }
        }
    }
    return n;
}

static int cmd_bench(const char *src_path, int runs) {
    if (runs < 1) runs = 5;
    char gen_nx[600];
    const char *eff = src_path;
    bool is_nxs = ends_with(src_path, ".nxs");
    if (is_nxs) {
        snprintf(gen_nx, sizeof(gen_nx), "%.540s.gen.nx", src_path);
        if (nx_transpile_easy_file(src_path, gen_nx) != 0) return 1;
        eff = gen_nx;
    }

    clock_t c0 = clock();
    Module mod = nx_load_module(eff);
    nx_monomorphize(&mod);
    nx_lower_tagged_enums(&mod);
    SemaResult sr = nx_sema_check(&mod);
    IrModule im = nx_ir_lower(&mod, &sr);
    size_t raw_ir = count_live_ir_insts(&im);
    nx_ir_optimize(&im);
    nx_ir_optimize_advanced(&im);
    nx_ir_prune_dead_functions(&im);
    if (nx_ir_verify(&im) != 0) { if (is_nxs) remove(gen_nx); return 1; }
    size_t opt_ir = count_live_ir_insts(&im);

    make_dir("build");
    make_dir("build/.nx_tmp");
    char tmp_exe[256];
    snprintf(tmp_exe, sizeof(tmp_exe), "build/.nx_tmp/bench_%lu.exe", nx_main_pid());
#ifdef _WIN32
    for (char *q = tmp_exe; *q; q++) if (*q == '/') *q = '\\';
#endif
    int rc = nx_emit_x64_pe_file(&im, tmp_exe);
    clock_t c1 = clock();
    if (is_nxs) remove(gen_nx);
    if (rc != 0) return 1;

    FILE *bf = fopen(tmp_exe, "rb");
    long exe_sz = 0;
    if (bf) { fseek(bf, 0, SEEK_END); exe_sz = ftell(bf); fclose(bf); }

    char run_cmd[512];
#ifdef _WIN32
    snprintf(run_cmd, sizeof(run_cmd), "\"%s\" >nul 2>&1", tmp_exe);
#else
    snprintf(run_cmd, sizeof(run_cmd), "\"%s\" >/dev/null 2>&1", tmp_exe);
#endif

    clock_t r0 = clock();
    for (int i = 0; i < runs; i++) {
        int er = system(run_cmd);
        if (er != 0) {
            remove(tmp_exe);
            fprintf(stderr, "[nexusc bench] Execution failed (exit=%d)\n", er);
            return 1;
        }
    }
    clock_t r1 = clock();
    remove(tmp_exe);

    double compile_ms = (double)(c1 - c0) * 1000.0 / (double)CLOCKS_PER_SEC;
    double avg_run_ms = ((double)(r1 - r0) * 1000.0 / (double)CLOCKS_PER_SEC) / (double)runs;

    printf("[nexusc bench] %s\n", src_path);
    printf("  Frontend + Opt + Direct x64 PE Compile : %.2f ms (Zero-GCC)\n", compile_ms);
    printf("  NX-IR Instructions (Raw -> Optimized)  : %zu -> %zu\n", raw_ir, opt_ir);
    printf("  Standalone PE32+ Binary Size           : %ld bytes\n", exe_sz);
    printf("  Native Execution Avg (%d runs)          : %.2f ms\n", runs, avg_run_ms);
    return 0;
}

static int cmd_init(const char *name) {
    char p_src[512], p_tests[512], p_build[512];
    char f_toml[600], f_main[600], f_test[600];

    make_dir(name);
    snprintf(p_src,   sizeof(p_src),   "%.400s/src",   name);
    snprintf(p_tests, sizeof(p_tests), "%.400s/tests", name);
    snprintf(p_build, sizeof(p_build), "%.400s/build", name);
    make_dir(p_src);
    make_dir(p_tests);
    make_dir(p_build);

    snprintf(f_toml, sizeof(f_toml), "%.400s/nexus.toml", name);
    snprintf(f_main, sizeof(f_main), "%.400s/src/main.nx", name);
    snprintf(f_test, sizeof(f_test), "%.400s/tests/basic_test.nx", name);

    char toml_buf[512];
    snprintf(toml_buf, sizeof(toml_buf),
             "[package]\nname = \"%.120s\"\nversion = \"0.1.0\"\nedition = \"2026\"\nentry = \"src/main.nx\"\ntarget = \"native\"\nmode = \"perf\"\nout = \"build/%.100s.exe\"\n",
             name, name);

    const char *main_tpl =
        "import \"std/str\"\n\n"
        "fn main() -> i32 {\n"
        "    let msg = Str::from_cstr(\"Hello from NEXUS 10.1.0!\")\n"
        "    msg.println()\n"
        "    return 0\n"
        "}\n";

    const char *test_tpl =
        "import \"std/test\"\n\n"
        "fn add(a: i64, b: i64) -> i64 {\n"
        "    return a + b\n"
        "}\n\n"
        "fn main() -> i32 {\n"
        "    assert_eq_i64(add(20, 22), 42, \"20 + 22 == 42\")\n"
        "    assert_true(add(-5, 5) == 0, \"inverse sum is zero\")\n"
        "    return 0\n"
        "}\n";

    if (!write_text_file(f_toml, toml_buf) ||
        !write_text_file(f_main, main_tpl) ||
        !write_text_file(f_test, test_tpl)) {
        return 1;
    }

    printf("[nexusc] Initialized NEXUS project '%s'\n", name);
    printf("  %s\n  %s\n  %s\n", f_toml, f_main, f_test);
    return 0;
}

static int run_single_test(const char *self_exe, const char *test_path) {
    char cmd[2048];
#ifdef _WIN32
    snprintf(cmd, sizeof(cmd), "\"\"%.700s\" run \"%.700s\"\"", self_exe, test_path);
#else
    snprintf(cmd, sizeof(cmd), "\"%.700s\" run \"%.700s\"", self_exe, test_path);
#endif
    clock_t t0 = clock();
    int rc = system(cmd);
    clock_t t1 = clock();
    double ms = (double)(t1 - t0) * 1000.0 / (double)CLOCKS_PER_SEC;
    if (rc == 0) {
        printf("  [PASS] %-36s (%.0f ms)\n", test_path, ms);
        return 0;
    }
    printf("  [FAIL] %-36s (exit=%d)\n", test_path, rc);
    return 1;
}

static int cmd_test(const char *self_exe, const char *target) {
    if (target && ends_with(target, ".nx")) {
        printf("[nexusc test] Running single test: %s\n", target);
        int fail = run_single_test(self_exe, target);
        printf("[nexusc test] Result: %s\n", fail == 0 ? "1 passed, 0 failed" : "0 passed, 1 failed");
        return fail;
    }

    const char *dir = target ? target : "tests";
    int passed = 0, failed = 0;
    printf("[nexusc test] Discovering *_test.nx in '%s'...\n", dir);

#ifdef _WIN32
    char pattern[600];
    snprintf(pattern, sizeof(pattern), "%.400s\\*_test.nx", dir);
    struct _finddata_t fd;
    intptr_t h = _findfirst(pattern, &fd);
    if (h != -1) {
        do {
            if ((fd.attrib & _A_SUBDIR) == 0) {
                char full[900];
                snprintf(full, sizeof(full), "%.400s\\%.260s", dir, fd.name);
                if (run_single_test(self_exe, full) == 0) passed++;
                else failed++;
            }
        } while (_findnext(h, &fd) == 0);
        _findclose(h);
    }
#else
    DIR *dp = opendir(dir);
    if (dp) {
        struct dirent *de;
        while ((de = readdir(dp)) != NULL) {
            if (ends_with(de->d_name, "_test.nx")) {
                char full[900];
                snprintf(full, sizeof(full), "%.400s/%.260s", dir, de->d_name);
                if (run_single_test(self_exe, full) == 0) passed++;
                else failed++;
            }
        }
        closedir(dp);
    }
#endif

    if (passed + failed == 0) {
        fprintf(stderr, "[nexusc test] No *_test.nx files found in '%s'\n", dir);
        return 1;
    }
    printf("[nexusc test] Summary: %d passed, %d failed (total %d)\n", passed, failed, passed + failed);
    return failed == 0 ? 0 : 1;
}

static void default_out_name(const char *in_path, const char *target, bool freestanding, char *out, size_t sz) {
    snprintf(out, sz - 12, "%s", in_path);
    char *dot = strrchr(out, '.');
    if (dot) *dot = '\0';
    if (strcmp(target, "wasm") == 0) strcat(out, ".wasm");
    else if (strcmp(target, "wasm-web") == 0) strcat(out, ".html");
    else if (strcmp(target, "linux-x64") == 0) strcat(out, ".elf");
    else if (strcmp(target, "arm64") == 0) strcat(out, ".arm64.elf");
    else if (strcmp(target, "macho-x64") == 0 || strcmp(target, "darwin-x64") == 0) strcat(out, ".x64.macho");
    else if (strcmp(target, "macho-arm64") == 0 || strcmp(target, "darwin-arm64") == 0 || strcmp(target, "macos") == 0) strcat(out, ".arm64.macho");
    else if (strcmp(target, "c") == 0) strcat(out, ".c");
    else if (strcmp(target, "llvm") == 0) strcat(out, ".ll");
    else strcat(out, freestanding ? ".o" : ".exe");
}

int main(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "--help") == 0) { usage(); return 0; }
    if (strcmp(argv[1], "--version") == 0) {
        printf("nexusc 10.1.0 (Universal Systems Compiler: Ownership+Closures + IR Verifier + Incremental Cache + Build Modes [perf/size/debug/lowpower] + 9 Targets [Win-x64/Linux-ELF64/ARM64/MachO-x64/MachO-ARM64/WASM/LLVM/Freestanding/Native])\n");
        return 0;
    }

    const char *mode = argv[1];
    if (strcmp(mode, "init") == 0) {
        if (argc < 3) { fprintf(stderr, "Usage: nexusc init <project_name>\n"); return 1; }
        return cmd_init(argv[2]);
    }
    if (strcmp(mode, "test") == 0) return cmd_test(argv[0], argc >= 3 ? argv[2] : NULL);
    if (strcmp(mode, "fmt") == 0) {
        if (argc < 3) { fprintf(stderr, "Usage: nexusc fmt <file.nx>\n"); return 1; }
        return cmd_fmt(argv[2]);
    }
    if (strcmp(mode, "repl") == 0) return cmd_repl(argv[0]);
    if (strcmp(mode, "pkg") == 0) return cmd_pkg(argc, argv);
    if (strcmp(mode, "docs") == 0) return cmd_docs(argc >= 3 ? argv[2] : NULL);
    if (strcmp(mode, "deploy") == 0) {
        if (argc < 3) { fprintf(stderr, "Usage: nexusc deploy <file.nx> [out_dir]\n"); return 1; }
        return cmd_deploy(argv[2], argc >= 4 ? argv[3] : NULL);
    }
    if (strcmp(mode, "studio") == 0) return cmd_studio(argc >= 3 ? argv[2] : NULL);
    if (strcmp(mode, "bench") == 0) {
        if (argc < 3) { fprintf(stderr, "Usage: nexusc bench <file.nx|.nxs> [runs]\n"); return 1; }
        return cmd_bench(argv[2], argc >= 4 ? atoi(argv[3]) : 5);
    }
    if (strcmp(mode, "--emit-nx") == 0) {
        if (argc < 3) { usage(); return 1; }
        make_dir("build");
        make_dir("build/.nx_tmp");
        char tmp_easy[256];
        snprintf(tmp_easy, sizeof(tmp_easy), "build/.nx_tmp/easy_%lu.nx", nx_main_pid());
        if (nx_transpile_easy_file(argv[2], tmp_easy) != 0) return 1;
        char *s = nx_read_file(tmp_easy); fputs(s, stdout); free(s); remove(tmp_easy);
        return 0;
    }

    NexusConfig cfg;
    bool has_toml = load_nexus_toml(&cfg);

    const char *path = NULL;
    int flag_start = 3;
    if ((strcmp(mode, "build") == 0 || strcmp(mode, "run") == 0) &&
        (argc < 3 || argv[2][0] == '-')) {
        if (has_toml && file_exists(cfg.entry)) {
            path = cfg.entry;
            flag_start = 2;
        } else if (file_exists("src/main.nx")) {
            path = "src/main.nx";
            flag_start = 2;
        } else {
            fprintf(stderr, "nexusc: no input file specified and 'src/main.nx' not found\n");
            return 1;
        }
    } else {
        if (argc < 3) { usage(); return 1; }
        path = argv[2];
    }

    if (strcmp(mode, "--tokens") == 0) {
        char *src = nx_read_file(path);
        TokenList tokens = nx_lex(path, src);
        nx_dump_tokens(&tokens);
        return 0;
    }

    const char *orig_path = path;
    char easy_tmp[1024];
    bool used_easy = ends_with(path, ".nxs");
    if (used_easy) {
        make_dir("build");
        make_dir("build/.nx_tmp");
        snprintf(easy_tmp, sizeof(easy_tmp), "build/.nx_tmp/easy_%lu.gen.nx", nx_main_pid());
        if (nx_transpile_easy_file(path, easy_tmp) != 0) return 1;
        path = easy_tmp;
    }
    Module mod = nx_load_module(path);
    if (used_easy) remove(easy_tmp);
    if (strcmp(mode, "--ast") == 0) { nx_dump_module(&mod); return 0; }

    nx_monomorphize(&mod);
    nx_lower_tagged_enums(&mod);
    SemaResult sr = nx_sema_check(&mod);
    if (strcmp(mode, "--check") == 0 || strcmp(mode, "check") == 0) { nx_dump_sema(&sr); return 0; }

    IrModule im = nx_ir_lower(&mod, &sr);
    if (strcmp(mode, "--ir-raw") == 0) { nx_ir_dump(&im); return 0; }

    nx_ir_optimize(&im);
    nx_ir_optimize_advanced(&im);
    if (strcmp(mode, "--verify-ir") == 0) {
        int vrc = nx_ir_verify(&im);
        if (vrc == 0) printf("[IR Verify OK] %s (%zu functions, %zu live insts)\n", orig_path, im.func_count, count_live_ir_insts(&im));
        return vrc;
    }
    if (strcmp(mode, "--ir") == 0) { nx_ir_dump(&im); return 0; }

    if (nx_ir_verify(&im) != 0) return 1;

    if (strcmp(mode, "--emit-c") == 0) return nx_emit_c_stream(&im, stdout, false);
    if (strcmp(mode, "--emit-llvm") == 0) return nx_emit_llvm_stream(&im, stdout);

    if (strcmp(mode, "build") == 0) {
        const char *out_file = (has_toml && flag_start == 2 && cfg.out[0]) ? cfg.out : NULL;
        const char *target = (has_toml && flag_start == 2 && cfg.target[0]) ? cfg.target : "native";
        NxBuildMode bmode = (has_toml && flag_start == 2 && cfg.mode[0]) ? parse_build_mode(cfg.mode) : NX_MODE_PERF;
        bool freestanding = (has_toml && flag_start == 2) ? cfg.freestanding : false;
        bool lto = false;
        bool no_cache = false;

        for (int i = flag_start; i < argc; i++) {
            if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) out_file = argv[++i];
            else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) target = argv[++i];
            else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) bmode = parse_build_mode(argv[++i]);
            else if (strcmp(argv[i], "--freestanding") == 0) freestanding = true;
            else if (strcmp(argv[i], "-g") == 0 || strcmp(argv[i], "--debug") == 0) bmode = NX_MODE_DEBUG;
            else if (strcmp(argv[i], "--lto") == 0) lto = true;
            else if (strcmp(argv[i], "--no-cache") == 0) no_cache = true;
            else if (!out_file) out_file = argv[i];
        }
        char out_buf[1024];
        if (!out_file) {
            default_out_name(orig_path, target, freestanding, out_buf, sizeof(out_buf));
            out_file = out_buf;
        }
        if (!freestanding && strcmp(target, "wasm") != 0 && strcmp(target, "wasm-web") != 0) {
            nx_ir_prune_dead_functions(&im);
        }
        bool dbg = (bmode == NX_MODE_DEBUG);
        int rc = 0;
        if (strcmp(target, "x64") == 0) {
            rc = nx_emit_x64_pe_file_ex(&im, out_file, dbg);
            if (rc == 0) printf("[nexusc] Built %s (direct native x86_64 PE32+ .exe -- ZERO gcc%s)\n", out_file, dbg ? ", CodeView+DWARF+COFF-syms" : "");
        } else if (strcmp(target, "linux-x64") == 0) {
            rc = nx_emit_elf64_file_ex(&im, out_file, dbg);
            if (rc == 0) printf("[nexusc] Built %s (direct Linux x86_64 ELF64 -- ZERO gcc/ld%s)\n", out_file, dbg ? ", symtab+DWARF4" : ", symtab");
        } else if (strcmp(target, "arm64") == 0) {
            rc = nx_emit_arm64_elf_file_ex(&im, out_file, dbg);
            if (rc == 0) printf("[nexusc] Built %s (direct ARM64/AArch64 ELF64 -- ZERO gcc/ld%s)\n", out_file, dbg ? ", symtab+DWARF4" : ", symtab");
        } else if (strcmp(target, "macho-x64") == 0 || strcmp(target, "darwin-x64") == 0) {
            rc = nx_emit_macho_file(&im, out_file, false, dbg);
            if (rc == 0) printf("[nexusc] Built %s (direct Apple x86_64 Mach-O -- ZERO ld64%s)\n", out_file, dbg ? ", LC_SYMTAB+DWARF4" : ", LC_SYMTAB");
        } else if (strcmp(target, "macho-arm64") == 0 || strcmp(target, "darwin-arm64") == 0 || strcmp(target, "macos") == 0) {
            rc = nx_emit_macho_file(&im, out_file, true, dbg);
            if (rc == 0) printf("[nexusc] Built %s (direct Apple Silicon ARM64 Mach-O -- ZERO ld64%s)\n", out_file, dbg ? ", LC_SYMTAB+DWARF4" : ", LC_SYMTAB");
        } else if (strcmp(target, "wasm") == 0) {
            rc = nx_emit_wasm_file(&im, out_file);
            if (rc == 0) printf("[nexusc] Built %s (native WebAssembly 1.0 binary)\n", out_file);
        } else if (strcmp(target, "wasm-web") == 0) {
            rc = nx_emit_wasm_html_file(&im, out_file);
            if (rc == 0) printf("[nexusc] Built %s (standalone WebAssembly HTML5 Canvas app)\n", out_file);
        } else if (strcmp(target, "c") == 0) {
            rc = nx_emit_c_file(&im, out_file, freestanding);
            if (rc == 0) printf("[nexusc] Emitted C11 source %s\n", out_file);
        } else if (strcmp(target, "llvm") == 0) {
            rc = nx_emit_llvm_file(&im, out_file);
            if (rc == 0) printf("[nexusc] Emitted LLVM IR %s\n", out_file);
        } else {
            bool cache_hit = false;
            rc = nx_build_exe_ex(&im, out_file, freestanding, bmode, lto, no_cache, &cache_hit);
            if (rc == 0) {
                printf("[nexusc] Built %s (%s%s)\n", out_file,
                       freestanding ? "freestanding kernel object" : build_mode_label(bmode, lto),
                       cache_hit ? ", cached" : "");
            }
        }
        return rc;
    }

    if (strcmp(mode, "run") == 0) {
        nx_ir_prune_dead_functions(&im);
        make_dir("build");
        make_dir("build/.nx_tmp");
        char tmp_exe[256];
        snprintf(tmp_exe, sizeof(tmp_exe), "build/.nx_tmp/nxrun_%lu.exe", nx_main_pid());
#ifdef _WIN32
        for (char *q = tmp_exe; *q; q++) if (*q == '/') *q = '\\';
#endif
        int rc = nx_build_exe_ex(&im, tmp_exe, false, NX_MODE_PERF, false, false, NULL);
        if (rc != 0) return rc;
        char run_cmd[512];
        snprintf(run_cmd, sizeof(run_cmd), "\"%s\"", tmp_exe);
        int exit_code = system(run_cmd);
        remove(tmp_exe);
        return exit_code;
    }

    usage();
    return 1;
}