#if defined(__linux__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
/*
 * NEXUS v26.0.0 -- Unified Toolchain CLI, Package Manager & Recursive Self-Contained Bundler (`nexus.exe`)
 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <ctype.h>
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define nx_mkdir(p) _mkdir(p)
#define EXE_EXT ".exe"
#define SEP '\\'
#else
#include <unistd.h>
#include <sys/stat.h>
#define nx_mkdir(p) mkdir(p, 0755)
#define EXE_EXT ""
#define SEP '/'
#endif

static char g_bin_dir[1024] = "";

static void init_bin_dir(const char *argv0) {
    (void)argv0;
#ifdef _WIN32
    GetModuleFileNameA(NULL, g_bin_dir, sizeof(g_bin_dir) - 1);
#else
    ssize_t n = readlink("/proc/self/exe", g_bin_dir, sizeof(g_bin_dir) - 1);
    if (n > 0) g_bin_dir[n] = '\0'; else snprintf(g_bin_dir, sizeof(g_bin_dir), "%s", argv0);
#endif
    char *s1 = strrchr(g_bin_dir, '/'), *s2 = strrchr(g_bin_dir, '\\');
    char *cut = s1 > s2 ? s1 : s2;
    if (cut) cut[1] = '\0'; else g_bin_dir[0] = '\0';
}

static bool file_exists(const char *p) { FILE *f = fopen(p, "rb"); if (!f) return false; fclose(f); return true; }

static int run_tool_cmd(const char *cmd) {
#ifdef _WIN32
    char wrapped[4608];
    snprintf(wrapped, sizeof(wrapped), "\"%s\"", cmd);
    return system(wrapped);
#else
    return system(cmd);
#endif
}

static void resolve_tool(const char *name, char *out, size_t cap) {
    snprintf(out, cap, "%s%s%s", g_bin_dir, name, EXE_EXT);
    if (file_exists(out)) return;
    snprintf(out, cap, "%s%s", name, EXE_EXT);
}
static int has_tool(const char *name) {
    char p[1024];
    snprintf(p, sizeof(p), "%s%s%s", g_bin_dir, name, EXE_EXT);
    return file_exists(p) ? 1 : 0;
}
static bool ends_with(const char *s, const char *suf);
static int selfhost_supports_build(const char *entry, int arg_start, int argc, char **argv) {
    if (!ends_with(entry, ".nx") || !has_tool("nexus_self")) return 0;
    for (int i = arg_start; i < argc; i++) {
        if (strcmp(argv[i], "--use-c") == 0 || strcmp(argv[i], "--mode") == 0 ||
            strcmp(argv[i], "--no-cache") == 0) return 0;
        if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
            const char *t = argv[i + 1];
            if (strcmp(t, "x64") != 0 && strcmp(t, "native") != 0 &&
                strcmp(t, "win64") != 0 && strcmp(t, "linux-x64") != 0 &&
                strcmp(t, "macho-x64") != 0 && strcmp(t, "c") != 0) {
                return 0;
            }
            i++;
        }
    }
    return 1;
}

static bool ends_with(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf);
    return a >= b && strcmp(s + a - b, suf) == 0;
}

static void write_text(const char *path, const char *txt) {
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "[nexus] failed to write %s\n", path); exit(1); }
    fwrite(txt, 1, strlen(txt), f);
    fclose(f);
}

static char *read_text(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return NULL; }
    char *b = (char *)malloc((size_t)sz + 1);
    size_t rd = fread(b, 1, (size_t)sz, f); b[rd] = '\0'; fclose(f);
    if (out_len) *out_len = rd;
    return b;
}

static void trim_inplace(char *s) {
    char *a = s; while (*a && isspace((unsigned char)*a)) a++;
    if (a != s) memmove(s, a, strlen(a) + 1);
    size_t l = strlen(s); while (l > 0 && isspace((unsigned char)s[l - 1])) s[--l] = '\0';
}

static bool parse_toml_field(const char *toml, const char *key, char *out, size_t cap) {
    const char *p = toml; size_t kl = strlen(key);
    while (*p) {
        const char *nl = strchr(p, '\n'); size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        char line[512]; if (ll >= sizeof(line)) ll = sizeof(line) - 1;
        memcpy(line, p, ll); line[ll] = '\0'; trim_inplace(line);
        if (strncmp(line, key, kl) == 0) {
            char *eq = strchr(line + kl, '=');
            if (eq) {
                eq++; trim_inplace(eq);
                if (*eq == '"') { eq++; char *q = strchr(eq, '"'); if (q) *q = '\0'; }
                snprintf(out, cap, "%s", eq);
                return true;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return false;
}

typedef struct { char *buf; size_t len, cap; } StrBuf;
static void sb_init(StrBuf *s) { s->cap = 4096; s->len = 0; s->buf = (char *)malloc(s->cap); s->buf[0] = '\0'; }
static void sb_add(StrBuf *s, const char *p, size_t n) {
    if (s->len + n + 2 > s->cap) { while (s->len + n + 2 > s->cap) s->cap *= 2; s->buf = (char *)realloc(s->buf, s->cap); }
    memcpy(s->buf + s->len, p, n); s->len += n; s->buf[s->len] = '\0';
}

static void dirname_of(const char *path, char *out, size_t cap) {
    snprintf(out, cap, "%s", path);
    char *s1 = strrchr(out, '/'), *s2 = strrchr(out, '\\');
    char *cut = s1 > s2 ? s1 : s2;
    if (cut) cut[1] = '\0'; else out[0] = '\0';
}

/* Recursively inline all `import "..."` modules + nexus_modules/ so standalone .exe runs from ANY folder! */
static bool inline_nxd_recursive(const char *path, StrBuf *out, char seen[][600], int *seen_cnt) {
    for (int i = 0; i < *seen_cnt; i++) { if (strcmp(seen[i], path) == 0) return true; }
    if (*seen_cnt < 64) snprintf(seen[(*seen_cnt)++], 600, "%s", path);

    size_t n = 0; char *src = read_text(path, &n);
    if (!src) return false;
    char base_dir[600]; dirname_of(path, base_dir, sizeof(base_dir));

    const char *p = src;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t ll = nl ? (size_t)(nl - p + 1) : strlen(p);
        const char *s = p;
        while (*s == ' ' || *s == '\t') s++;
        if (strncmp(s, "import", 6) == 0 && (s[6] == ' ' || s[6] == '\t')) {
            const char *q1 = strchr(s + 6, '"');
            const char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
            if (q1 && q2 && (!nl || q2 < nl)) {
                char rel[512]; size_t rl = (size_t)(q2 - q1 - 1); if (rl > 500) rl = 500;
                memcpy(rel, q1 + 1, rl); rel[rl] = '\0';
                char full[600]; bool found = false;
                const char *tries[5] = { "%s%s", "%s", "nexus_modules/%s", "nexus_modules/%s.nxd", "nexus_modules/%s/src/lib.nxd" };
                for (int ti = 0; ti < 5 && !found; ti++) {
                    if (ti == 0) snprintf(full, sizeof(full), tries[ti], base_dir, rel);
                    else snprintf(full, sizeof(full), tries[ti], rel);
                    if (file_exists(full)) { found = inline_nxd_recursive(full, out, seen, seen_cnt); }
                }
                if (!found) fprintf(stderr, "[nexus build] warning: could not inline import \"%s\"\n", rel);
                if (!nl) break;
                p = nl + 1; continue;
            }
        }
        sb_add(out, p, ll);
        if (!nl) break;
        p = nl + 1;
    }
    sb_add(out, "\n", 1);
    free(src);
    return true;
}

static int bundle_nxd_exe(const char *src_path, const char *out_exe) {
    char dyn[1024]; resolve_tool("nexus-dyn", dyn, sizeof(dyn));
    size_t elen = 0; char *ebuf = read_text(dyn, &elen);
    if (!ebuf) { fprintf(stderr, "[nexus build] failed reading %s\n", dyn); return 1; }
    StrBuf merged; sb_init(&merged);
    char seen[64][600]; int seen_cnt = 0;
    if (!inline_nxd_recursive(src_path, &merged, seen, &seen_cnt)) {
        fprintf(stderr, "[nexus build] failed reading %s\n", src_path);
        free(ebuf); free(merged.buf); return 1;
    }
    FILE *f = fopen(out_exe, "wb");
    if (!f) { fprintf(stderr, "[nexus build] failed creating %s\n", out_exe); free(ebuf); free(merged.buf); return 1; }
    uint32_t ulen = (uint32_t)merged.len;
    fwrite(ebuf, 1, elen, f);
    fwrite(merged.buf, 1, merged.len, f);
    fwrite(&ulen, 1, 4, f);
    fwrite("NXDYN10!", 1, 8, f);
    fclose(f);
    printf("[nexus build] Exported 100%% portable standalone binary (%d module(s) inlined): %s (%zu bytes)\n",
           seen_cnt, out_exe, elen + merged.len + 12);
    free(ebuf); free(merged.buf);
    return 0;
}

static int cmd_init(const char *name) {
    char p[512];
    nx_mkdir(name);
    snprintf(p, sizeof(p), "%s%csrc", name, SEP); nx_mkdir(p);
    snprintf(p, sizeof(p), "%s%ctests", name, SEP); nx_mkdir(p);
    snprintf(p, sizeof(p), "%s%cnexus_modules", name, SEP); nx_mkdir(p);
    char toml[1024];
    snprintf(toml, sizeof(toml), "[package]\nname = \"%s\"\nversion = \"0.1.0\"\nentry = \"src/main.nxd\"\n\n[dependencies]\n", name);
    snprintf(p, sizeof(p), "%s%cnexus.toml", name, SEP); write_text(p, toml);
    snprintf(p, sizeof(p), "%s%csrc%cmain.nxd", name, SEP, SEP);
    write_text(p, "// NEXUS v26.0.0 Project\nprint(\"Hello from NEXUS package!\")\n");
    snprintf(p, sizeof(p), "%s%ctests%cmain_test.nxd", name, SEP, SEP);
    write_text(p, "assert(2 + 2 == 4, \"basic math\")\nprint(\"[PASS] main_test.nxd\")\n");
    printf("[nexus init] Created NEXUS project '%s/' (nexus.toml + src/main.nxd + tests/)\n", name);
    return 0;
}

static int copy_dir_cmd(const char *src, const char *dst) {
    char cmd[2048];
#ifdef _WIN32
    snprintf(cmd, sizeof(cmd), "xcopy /E /I /Y /Q \"%s\" \"%s\" >nul", src, dst);
#else
    snprintf(cmd, sizeof(cmd), "cp -r \"%s\" \"%s\"", src, dst);
#endif
    return system(cmd);
}

static int cmd_install(void) {
    char *toml = read_text("nexus.toml", NULL);
    if (!toml) { fprintf(stderr, "[nexus install] nexus.toml not found\n"); return 1; }
    nx_mkdir("nexus_modules");
    FILE *lock = fopen("nexus.lock", "wb");
    if (lock) fprintf(lock, "# NEXUS Package Lockfile v26.0.0\n");
    bool in_deps = false; int installed = 0; const char *p = toml;
    while (*p) {
        const char *nl = strchr(p, '\n'); size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        char line[512]; if (ll >= sizeof(line)) ll = sizeof(line) - 1;
        memcpy(line, p, ll); line[ll] = '\0'; trim_inplace(line);
        if (line[0] == '[') in_deps = (strcmp(line, "[dependencies]") == 0);
        else if (in_deps && line[0] && line[0] != '#') {
            char *eq = strchr(line, '=');
            if (eq) {
                *eq = '\0'; char pkg[128], src[384];
                snprintf(pkg, sizeof(pkg), "%s", line); trim_inplace(pkg);
                snprintf(src, sizeof(src), "%s", eq + 1); trim_inplace(src);
                if (src[0] == '"') { memmove(src, src + 1, strlen(src)); char *q = strchr(src, '"'); if (q) *q = '\0'; }
                char dst[512]; snprintf(dst, sizeof(dst), "nexus_modules%c%s", SEP, pkg);
                int rc = 0;
                if (strncmp(src, "http://", 7) == 0 || strncmp(src, "https://", 8) == 0 || ends_with(src, ".git")) {
                    char gcmd[1024];
                    snprintf(gcmd, sizeof(gcmd), "git clone --depth 1 \"%s\" \"%s\"", src, dst);
                    rc = system(gcmd);
                } else {
                    rc = copy_dir_cmd(src, dst);
                }
                if (rc != 0) { fprintf(stderr, "[nexus install] failed installing '%s'\n", pkg); free(toml); if (lock) fclose(lock); return 1; }
                printf("  [pkg] installed %s <- %s\n", pkg, src);
                if (lock) fprintf(lock, "%s = \"%s\"\n", pkg, src);
                installed++;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (lock) fclose(lock);
    free(toml);
    printf("[nexus install] Resolved %d package(s) into nexus_modules/ (nexus.lock updated)\n", installed);
    return 0;
}

static int cmd_fmt(const char *path) {
    char *src = read_text(path, NULL);
    if (!src) { fprintf(stderr, "[nexus fmt] cannot read %s\n", path); return 1; }
    StrBuf out; sb_init(&out);
    int indent = 0;
    const char *p = src;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t ll = nl ? (size_t)(nl - p) : strlen(p);
        while (ll > 0 && (p[ll - 1] == '\r' || p[ll - 1] == ' ' || p[ll - 1] == '\t')) ll--;
        const char *s = p;
        while ((size_t)(s - p) < ll && (*s == ' ' || *s == '\t')) s++;
        size_t sl = ll - (size_t)(s - p);
        if (sl == 0) {
            sb_add(&out, "\n", 1);
        } else {
            int lead_close = 0;
            for (size_t k = 0; k < sl && s[k] == '}'; k++) lead_close++;
            int cur_ind = indent - lead_close;
            if (cur_ind < 0) cur_ind = 0;
            for (int i = 0; i < cur_ind * 4; i++) sb_add(&out, " ", 1);
            sb_add(&out, s, sl);
            sb_add(&out, "\n", 1);
            bool in_str = false;
            int delta = 0;
            for (size_t k = 0; k < sl; k++) {
                char c = s[k];
                if (in_str) { if (c == '\\' && k + 1 < sl) k++; else if (c == '"') in_str = false; continue; }
                if (c == '/' && k + 1 < sl && s[k + 1] == '/') break;
                if (c == '"') { in_str = true; continue; }
                if (c == '{') delta++;
                else if (c == '}') delta--;
            }
            indent += delta;
            if (indent < 0) indent = 0;
        }
        if (!nl) break;
        p = nl + 1;
    }
    write_text(path, out.buf);
    free(out.buf); free(src);
    printf("[nexus fmt] Formatted %s\n", path);
    return 0;
}

static int cmd_add(const char *pkg, const char *src) {
    char *toml = read_text("nexus.toml", NULL);
    if (!toml) { fprintf(stderr, "[nexus add] Run inside a project with nexus.toml\n"); return 1; }
    FILE *f = fopen("nexus.toml", "ab");
    if (f) { if (!strstr(toml, "[dependencies]")) fprintf(f, "\n[dependencies]\n"); fprintf(f, "%s = \"%s\"\n", pkg, src); fclose(f); }
    free(toml); return cmd_install();
}

/* Recursive Scoped Module Pre-Bundler for Standalone `nexus build` */
static char *nx_cli_read_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t rd = fread(buf, 1, (size_t)sz, f);
    buf[rd] = '\0';
    fclose(f);
    if (out_len) *out_len = rd;
    return buf;
}

static void nx_cli_dirname(const char *path, char *out, size_t sz) {
    snprintf(out, sz, "%s", path);
    char *s1 = strrchr(out, '/');
    char *s2 = strrchr(out, '\\');
    char *cut = (s1 > s2) ? s1 : s2;
    if (cut) cut[1] = '\0';
    else out[0] = '\0';
}

static void nx_cli_collect_scoped(const char *src, const char *base_dir, FILE *out_fp, char seen[64][260], int *seen_cnt) {
    const char *p = src;
    while (*p) {
        const char *ls = p;
        while (*p && *p != '\n') p++;
        const char *le = p;
        if (*p == '\n') p++;
        while (ls < le && (*ls == ' ' || *ls == '\t' || *ls == '\r')) ls++;
        if ((size_t)(le - ls) < 12 || strncmp(ls, "import", 6) != 0 || (ls[6] != ' ' && ls[6] != '\t')) continue;
        const char *q = ls + 6;
        while (q < le && (*q == ' ' || *q == '\t')) q++;
        if (q >= le || *q != '"') continue;
        q++;
        const char *ms = q;
        while (q < le && *q != '"') q++;
        if (q >= le || *q != '"') continue;
        size_t mlen = (size_t)(q - ms);
        if (mlen == 0 || mlen >= 240) continue;
        q++;
        while (q < le && (*q == ' ' || *q == '\t')) q++;
        if ((size_t)(le - q) < 3 || q[0] != 'a' || q[1] != 's' || (q[2] != ' ' && q[2] != '\t')) continue;

        char req[260];
        memcpy(req, ms, mlen); req[mlen] = '\0';
        int dup = 0;
        for (int i = 0; i < *seen_cnt; i++) { if (strcmp(seen[i], req) == 0) { dup = 1; break; } }
        if (dup || *seen_cnt >= 64) continue;
        snprintf(seen[*seen_cnt], 260, "%s", req);
        (*seen_cnt)++;

        const char *hm = getenv("USERPROFILE");
        if (!hm) hm = getenv("HOME");
        if (!hm) hm = ".";
        char cands[8][1024];
        snprintf(cands[0], sizeof(cands[0]), "%s%s.nxd", base_dir, req);
        snprintf(cands[1], sizeof(cands[1]), "%s%s", base_dir, req);
        snprintf(cands[2], sizeof(cands[2]), "%s.nxd", req);
        snprintf(cands[3], sizeof(cands[3]), "%s", req);
        snprintf(cands[4], sizeof(cands[4]), "%s/.nexus/%s.nxd", hm, req);
        snprintf(cands[5], sizeof(cands[5]), "%s/.nexus/std/%s.nxd", hm, req);
        snprintf(cands[6], sizeof(cands[6]), "nexus_modules/%s/src/lib.nxd", req);
        snprintf(cands[7], sizeof(cands[7]), "nexus_modules/%s/lib.nxd", req);
        char *msrc = NULL; size_t slen = 0; char mpath[1024] = "";
        for (int ci = 0; ci < 8; ci++) {
            msrc = nx_cli_read_file(cands[ci], &slen);
            if (msrc) { snprintf(mpath, sizeof(mpath), "%s", cands[ci]); break; }
        }
        if (!msrc) continue;
        char mdir[600];
        nx_cli_dirname(mpath, mdir, sizeof(mdir));
        nx_cli_collect_scoped(msrc, mdir, out_fp, seen, seen_cnt);

        fprintf(out_fp, "module_register_hex(\"%s\", \"", req);
        for (size_t k = 0; k < slen; k++) fprintf(out_fp, "%02x", (unsigned char)msrc[k]);
        fprintf(out_fp, "\")\n");
        free(msrc);
    }
}

static int nx_prepare_scoped_bundle(const char *entry, char *out_tmp, size_t out_sz) {
    size_t elen = strlen(entry);
    if (elen < 4 || strcmp(entry + elen - 4, ".nxd") != 0) return 0;
    size_t slen = 0;
    char *src = nx_cli_read_file(entry, &slen);
    if (!src) return 0;
    if (!strstr(src, "import ") || !strstr(src, " as ")) { free(src); return 0; }
    char dir[600];
    nx_cli_dirname(entry, dir, sizeof(dir));
    snprintf(out_tmp, out_sz, "%s.nexus_scoped_tmp.nxd", dir);
    FILE *fp = fopen(out_tmp, "wb");
    if (!fp) { free(src); out_tmp[0] = '\0'; return 0; }
    char seen[64][260];
    int seen_cnt = 0;
    nx_cli_collect_scoped(src, dir, fp, seen, &seen_cnt);
    if (seen_cnt == 0) {
        fclose(fp);
        remove(out_tmp);
        out_tmp[0] = '\0';
        free(src);
        return 0;
    }
    const char *p = src;
    while (*p) {
        const char *line_start = p;
        while (*p && *p != '\n') p++;
        const char *line_end = p;
        int has_nl = (*p == '\n');
        if (has_nl) p++;

        const char *le = line_end;
        if (le > line_start && le[-1] == '\r') le--;
        const char *ls = line_start;
        while (ls < le && (*ls == ' ' || *ls == '\t')) ls++;

        int rewritten = 0;
        if ((size_t)(le - ls) >= 12 && strncmp(ls, "import", 6) == 0 && (ls[6] == ' ' || ls[6] == '\t')) {
            const char *q = ls + 6;
            while (q < le && (*q == ' ' || *q == '\t')) q++;
            if (q < le && *q == '"') {
                q++;
                const char *ms = q;
                while (q < le && *q != '"') q++;
                if (q < le && *q == '"' && q > ms) {
                    const char *me = q;
                    q++;
                    while (q < le && (*q == ' ' || *q == '\t')) q++;
                    if ((size_t)(le - q) >= 3 && q[0] == 'a' && q[1] == 's' && (q[2] == ' ' || q[2] == '\t')) {
                        q += 2;
                        while (q < le && (*q == ' ' || *q == '\t')) q++;
                        const char *as_s = q;
                        while (q < le && ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '_')) q++;
                        if (q > as_s) {
                            if (ls > line_start) fwrite(line_start, 1, (size_t)(ls - line_start), fp);
                            fwrite(as_s, 1, (size_t)(q - as_s), fp);
                            fputs(" = module_load(\"", fp);
                            fwrite(ms, 1, (size_t)(me - ms), fp);
                            fputs("\")", fp);
                            if (q < le) fwrite(q, 1, (size_t)(le - q), fp);
                            if (has_nl) fputc('\n', fp);
                            rewritten = 1;
                        }
                    }
                }
            }
        }
        if (!rewritten) {
            if (line_end > line_start) fwrite(line_start, 1, (size_t)(line_end - line_start), fp);
            if (has_nl) fputc('\n', fp);
        }
    }
    fclose(fp);
    free(src);
    return 1;
}

static int nx_cli_main_impl(int argc, char **argv);
static int nx_file_exists_local(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

static int nx_run_tool_nxd(const char *argv0, const char *subcmd, int argc, char **argv) {
    const char *hm = getenv("USERPROFILE");
    if (!hm) hm = getenv("HOME");
    if (!hm) hm = ".";

    char exe_dir[1024] = "";
    if (argv0) {
        snprintf(exe_dir, sizeof(exe_dir), "%s", argv0);
        char *sl = strrchr(exe_dir, '/');
        char *bs = strrchr(exe_dir, '\\');
        char *cut = sl > bs ? sl : bs;
        if (cut) cut[1] = '\0'; else exe_dir[0] = '\0';
    }

#ifdef _WIN32
    const char *vm_name = "nexus-dyn.exe";
#else
    const char *vm_name = "nexus-dyn";
#endif

    char vm_cands[4][1024];
    snprintf(vm_cands[0], sizeof(vm_cands[0]), "%s%s", exe_dir, vm_name);
    snprintf(vm_cands[1], sizeof(vm_cands[1]), "build/%s", vm_name);
    snprintf(vm_cands[2], sizeof(vm_cands[2]), "%s/.nexus/bin/%s", hm, vm_name);
    snprintf(vm_cands[3], sizeof(vm_cands[3]), "%s", vm_name);
    const char *vm_path = vm_cands[3];
    for (int i = 0; i < 3; i++) {
        if (nx_file_exists_local(vm_cands[i])) { vm_path = vm_cands[i]; break; }
    }

    char tool_cands[3][1024];
    snprintf(tool_cands[0], sizeof(tool_cands[0]), "tools/nexus-%s.nxd", subcmd);
    snprintf(tool_cands[1], sizeof(tool_cands[1]), "%s../tools/nexus-%s.nxd", exe_dir, subcmd);
    snprintf(tool_cands[2], sizeof(tool_cands[2]), "%s/.nexus/tools/nexus-%s.nxd", hm, subcmd);
    const char *tool_path = NULL;
    for (int i = 0; i < 3; i++) {
        if (nx_file_exists_local(tool_cands[i])) { tool_path = tool_cands[i]; break; }
    }
    if (!tool_path) {
        fprintf(stderr, "[nexus %s] Error: could not locate tools/nexus-%s.nxd\n", subcmd, subcmd);
        return 1;
    }

    char cmd[8192];
    size_t pos = 0;
#ifdef _WIN32
    pos += (size_t)snprintf(cmd + pos, sizeof(cmd) - pos, "\"\"%s\" \"%s\"", vm_path, tool_path);
#else
    pos += (size_t)snprintf(cmd + pos, sizeof(cmd) - pos, "\"%s\" \"%s\"", vm_path, tool_path);
#endif
    for (int i = 2; i < argc && pos + 8 < sizeof(cmd); i++) {
        pos += (size_t)snprintf(cmd + pos, sizeof(cmd) - pos, " \"%s\"", argv[i]);
    }
#ifdef _WIN32
    if (pos + 2 < sizeof(cmd)) { cmd[pos++] = '"'; cmd[pos] = '\0'; }
#endif
    int rc = system(cmd);
#ifdef _WIN32
    return rc;
#else
    return rc == 0 ? 0 : ((rc >> 8) & 0xFF ? ((rc >> 8) & 0xFF) : 1);
#endif
}
int main(int argc, char **argv) {
    if (argc >= 2 && (strcmp(argv[1], "lint") == 0 || strcmp(argv[1], "doc") == 0 || strcmp(argv[1], "typecheck") == 0 ||
                      (strcmp(argv[1], "fmt") == 0 && (argc < 3 || (!ends_with(argv[2], ".nx") && !ends_with(argv[2], ".nxs")))))) {
        return nx_run_tool_nxd(argv[0], argv[1], argc, argv);
    }

    char tmp_b[1024] = "";
    if (argc >= 3 && strcmp(argv[1], "build") == 0 && nx_prepare_scoped_bundle(argv[2], tmp_b, sizeof(tmp_b))) {
        argv[2] = tmp_b;
    }
    int rc = nx_cli_main_impl(argc, argv);
    if (tmp_b[0]) remove(tmp_b);
    return rc;
}
static int nx_cli_main_impl(int argc, char **argv) {
    init_bin_dir(argv[0]);
    if (argc < 2 || strcmp(argv[1], "help") == 0 || strcmp(argv[1], "--help") == 0) {
        puts("NEXUS v26.0.0 -- Universal Language CLI, Package Manager & Portable Bundler");
        puts("  nexus repl                     Launch Interactive NEXUS REPL");
        puts("  nexus init <name>              Create a new project (nexus.toml)");
        puts("  nexus add <pkg> <path|git>     Add and install dependency into nexus_modules/");
        puts("  nexus install                  Install dependencies from nexus.toml");
        puts("  nexus run [file] [args...]     Run project entry or script (.nxd/.nx/.nxs)");
        puts("  nexus build [file] [-o out]    Build 100% portable standalone .exe or cross-target");
        puts("  nexus fmt <file>               Format NEXUS source file (4-space clean style)");
        puts("  nexus check <file>             Verify syntax & bytecode without running");
        puts("  nexus profile <file>           Run with per-function JIT tier & call profiler");
        puts("  nexus debug <file>             Launch interactive step-through VM debugger");
        puts("  nexus lsp                      Start JSON-RPC 2.0 Language Server (VS Code/Neovim)");
        puts("  nexus bindgen <h> <lib> <out>  Auto-generate NEXUS FFI bindings from C header");
        puts("  nexus pkg <publish|search|install|verify>  Versioned SHA-256 package registry");
        puts("  nexus selfhost <args...>       Invoke Stage-3 self-hosted compiler directly");
        puts("  nexus test                     Run compiler & runtime test suites");
        puts("  nexus studio                   Launch NEXUS Studio Ultimate IDE");
        return 0;
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0) {
        puts("NEXUS 1.0.0 (v26.0.0) (Cross-Fn x86_64 Int64/SSE2 JIT + Packed Tensor Compute + Tracing GC + 7-Target Compiler + Portable Bundler + REPL)");
        return 0;
    }
    if (strcmp(argv[1], "repl") == 0) {
        char tool[1024], cmd[1200]; resolve_tool("nexus-dyn", tool, sizeof(tool));
        snprintf(cmd, sizeof(cmd), "\"%s\" --repl", tool);
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "fmt") == 0 && argc >= 3) {
        if (ends_with(argv[2], ".nx") || ends_with(argv[2], ".nxs")) {
            char tool[1024], cmd[2048]; resolve_tool("nexusc", tool, sizeof(tool));
            snprintf(cmd, sizeof(cmd), "\"%s\" fmt \"%s\"", tool, argv[2]);
            return run_tool_cmd(cmd);
        }
        return cmd_fmt(argv[2]);
    }
    if (strcmp(argv[1], "bench") == 0 && argc >= 3) {
        char tool[1024], cmd[2048]; resolve_tool("nexusc", tool, sizeof(tool));
        snprintf(cmd, sizeof(cmd), "\"%s\" bench \"%s\"", tool, argv[2]);
        for (int i = 3; i < argc; i++) {
            if (strlen(cmd) + strlen(argv[i]) + 4 < sizeof(cmd)) { strcat(cmd, " \""); strcat(cmd, argv[i]); strcat(cmd, "\""); }
        }
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "deploy") == 0 && argc >= 3) {
        char tool[1024], cmd[2048]; resolve_tool("nexusc", tool, sizeof(tool));
        snprintf(cmd, sizeof(cmd), "\"%s\" deploy \"%s\"", tool, argv[2]);
        for (int i = 3; i < argc; i++) {
            if (strlen(cmd) + strlen(argv[i]) + 4 < sizeof(cmd)) { strcat(cmd, " \""); strcat(cmd, argv[i]); strcat(cmd, "\""); }
        }
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "docs") == 0) {
        char tool[1024], cmd[2048]; resolve_tool("nexusc", tool, sizeof(tool));
        if (argc >= 3) snprintf(cmd, sizeof(cmd), "\"%s\" docs \"%s\"", tool, argv[2]);
        else snprintf(cmd, sizeof(cmd), "\"%s\" docs", tool);
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "debug") == 0 && argc >= 3) {
        char tool[1024], cmd[1600]; resolve_tool("nexus-dyn", tool, sizeof(tool));
        snprintf(cmd, sizeof(cmd), "\"%s\" --debug \"%s\"", tool, argv[2]);
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "lsp") == 0) {
        char cmd[1600];
        if (file_exists("tools/lsp/nexus-lsp.js")) snprintf(cmd, sizeof(cmd), "node \"tools/lsp/nexus-lsp.js\"");
        else {
            const char *hm = getenv("USERPROFILE"); if (!hm) hm = getenv("HOME");
            snprintf(cmd, sizeof(cmd), "node \"%s/.nexus/tools/lsp/nexus-lsp.js\"", hm ? hm : ".");
        }
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "bindgen") == 0 && argc >= 5) {
        char script[1024], cmd[2048];
        if (file_exists("tools/c2nexus.js")) snprintf(script, sizeof(script), "tools/c2nexus.js");
        else { const char *hm = getenv("USERPROFILE"); if (!hm) hm = getenv("HOME"); snprintf(script, sizeof(script), "%s/.nexus/tools/c2nexus.js", hm ? hm : "."); }
        snprintf(cmd, sizeof(cmd), "node \"%s\" \"%s\" \"%s\" \"%s\"", script, argv[2], argv[3], argv[4]);
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "pkg") == 0 && argc >= 3) {
        char script[1024], cmd[2048];
        if (file_exists("tools/nexus-pkg.js")) snprintf(script, sizeof(script), "tools/nexus-pkg.js");
        else { const char *hm = getenv("USERPROFILE"); if (!hm) hm = getenv("HOME"); snprintf(script, sizeof(script), "%s/.nexus/tools/nexus-pkg.js", hm ? hm : "."); }
        if (argc >= 4) snprintf(cmd, sizeof(cmd), "node \"%s\" \"%s\" \"%s\"", script, argv[2], argv[3]);
        else snprintf(cmd, sizeof(cmd), "node \"%s\" \"%s\"", script, argv[2]);
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "profile") == 0 && argc >= 3) {
        char tool[1024], cmd[1600]; resolve_tool("nexus-dyn", tool, sizeof(tool));
        snprintf(cmd, sizeof(cmd), "\"%s\" --profile \"%s\"", tool, argv[2]);
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "selfhost") == 0) {
        char tool[1024], cmd[4096]; resolve_tool("nexus_self", tool, sizeof(tool));
        snprintf(cmd, sizeof(cmd), "\"%s\"", tool);
        for (int i = 2; i < argc; i++) {
            if (strlen(cmd) + strlen(argv[i]) + 4 < sizeof(cmd)) { strcat(cmd, " \""); strcat(cmd, argv[i]); strcat(cmd, "\""); }
        }
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "check") == 0 && argc >= 3) {
        char tool[1024], cmd[1600];
        if (ends_with(argv[2], ".nxd")) { resolve_tool("nexus-dyn", tool, sizeof(tool)); snprintf(cmd, sizeof(cmd), "\"%s\" --check \"%s\"", tool, argv[2]); }
        else if (ends_with(argv[2], ".nx") && has_tool("nexus_self")) { resolve_tool("nexus_self", tool, sizeof(tool)); snprintf(cmd, sizeof(cmd), "\"%s\" check \"%s\"", tool, argv[2]); }
        else { resolve_tool("nexusc", tool, sizeof(tool)); snprintf(cmd, sizeof(cmd), "\"%s\" check \"%s\"", tool, argv[2]); }
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "init") == 0 && argc >= 3) return cmd_init(argv[2]);
    if (strcmp(argv[1], "install") == 0) return cmd_install();
    if (strcmp(argv[1], "add") == 0 && argc >= 4) return cmd_add(argv[2], argv[3]);
    if (strcmp(argv[1], "studio") == 0) {
        char st[1024], cmd[1200]; resolve_tool("NEXUS-Studio", st, sizeof(st));
        snprintf(cmd, sizeof(cmd), "\"%s\"", st); return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "run") == 0) {
        char entry[512] = ""; int arg_start = 2;
        if (argc >= 3 && argv[2][0] != '-') { snprintf(entry, sizeof(entry), "%s", argv[2]); arg_start = 3; }
        else {
            char *toml = read_text("nexus.toml", NULL);
            if (!toml || !parse_toml_field(toml, "entry", entry, sizeof(entry))) { fprintf(stderr, "[nexus run] No entry found\n"); free(toml); return 1; }
            free(toml);
        }
        char tool[1024], cmd[4096];
        if (ends_with(entry, ".nxd")) { resolve_tool("nexus-dyn", tool, sizeof(tool)); snprintf(cmd, sizeof(cmd), "\"%s\" \"%s\"", tool, entry); }
        else if (ends_with(entry, ".nx") && arg_start == argc && has_tool("nexus_self")) { resolve_tool("nexus_self", tool, sizeof(tool)); snprintf(cmd, sizeof(cmd), "\"%s\" run \"%s\"", tool, entry); }
        else { resolve_tool("nexusc", tool, sizeof(tool)); snprintf(cmd, sizeof(cmd), "\"%s\" run \"%s\"", tool, entry); }
        for (int i = arg_start; i < argc; i++) {
            if (strcmp(argv[i], "--use-c") == 0) continue;
            if (strlen(cmd) + strlen(argv[i]) + 4 < sizeof(cmd)) { strcat(cmd, " \""); strcat(cmd, argv[i]); strcat(cmd, "\""); }
        }
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "build") == 0) {
        char entry[512] = ""; int arg_start = 2;
        if (argc >= 3 && argv[2][0] != '-') { snprintf(entry, sizeof(entry), "%s", argv[2]); arg_start = 3; }
        else {
            char *toml = read_text("nexus.toml", NULL);
            if (!toml || !parse_toml_field(toml, "entry", entry, sizeof(entry))) { fprintf(stderr, "[nexus build] No input file\n"); free(toml); return 1; }
            free(toml);
        }
        if (ends_with(entry, ".nxd")) {
            const char *out_p = "app_standalone" EXE_EXT;
            for (int i = arg_start; i + 1 < argc; i++) { if (strcmp(argv[i], "-o") == 0) out_p = argv[i + 1]; }
            return bundle_nxd_exe(entry, out_p);
        }
        char tool[1024], cmd[4096];
        int use_self = selfhost_supports_build(entry, arg_start, argc, argv);
        resolve_tool(use_self ? "nexus_self" : "nexusc", tool, sizeof(tool));
        snprintf(cmd, sizeof(cmd), "\"%s\" build \"%s\"", tool, entry);
        for (int i = arg_start; i < argc; i++) {
            if (strcmp(argv[i], "--use-c") == 0) continue;
            if (strlen(cmd) + strlen(argv[i]) + 2 < sizeof(cmd)) { strcat(cmd, " "); strcat(cmd, argv[i]); }
        }
        return run_tool_cmd(cmd);
    }
    if (strcmp(argv[1], "test") == 0) {
        int rc = 0;
        if (file_exists("tests/core_lang_test.nx")) {
            char tool[1024], cmd[1400]; resolve_tool("nexusc", tool, sizeof(tool));
            snprintf(cmd, sizeof(cmd), "\"%s\" test", tool);
            rc |= run_tool_cmd(cmd);
        }
        char dyn[1024]; resolve_tool("nexus-dyn", dyn, sizeof(dyn));
        const char *dyn_tests[] = {
            "examples/v11_power_test.nxd",
            "examples/v12_jit_test.nxd",
            "examples/v14_complete_test.nxd",
            "examples/v15_production_test.nxd",
            "examples/v16_complete_test.nxd",
            "examples/v17_complete_test.nxd",
            "examples/v18_complete_test.nxd",
            "examples/v19_complete_test.nxd",
            "examples/v20_flagship_torture.nxd",
            "examples/v21_safety_fuzz_test.nxd",
            "examples/v22_ic_avx2_bench.nxd",
            "examples/v23_async_wal_sql_test.nxd",
            "examples/v24_platform_gfx_test.nxd",
            "examples/v25_tooling_ecosystem_test.nxd",
            "examples/v26_flagship_1_0_test.nxd",
            "examples/v26_hardening_audit_test.nxd",
            "examples/v27_stdlib_frameworks_test.nxd",
            "examples/v28_flagship_soak_test.nxd",
            "examples/v29_test_framework_test.nxd",
            "examples/v30_stats_matrix_test.nxd",
            "examples/v31_devtools_test.nxd",
            "examples/v32_ml_dataframe_test.nxd",
            "examples/v33_interop_media_test.nxd",
            "examples/v34_typecheck_schema_test.nxd",
            "tests/main_test.nxd"
        };
        int dpass = 0;
        for (size_t i = 0; i < sizeof(dyn_tests) / sizeof(dyn_tests[0]); i++) {
            if (file_exists(dyn_tests[i])) {
                char cmd[1400];
                snprintf(cmd, sizeof(cmd), "\"%s\" \"%s\"", dyn, dyn_tests[i]);
                if (run_tool_cmd(cmd) != 0) rc = 1;
                else dpass++;
            }
        }
        if (dpass > 0) printf("[nexus test] Dynamic JIT+GC Suites: %d verified (exit=%d)\n", dpass, rc);
        return rc;
    }
    fprintf(stderr, "[nexus] Unknown command '%s'. Run 'nexus help'.\n", argv[1]);
    return 1;
}