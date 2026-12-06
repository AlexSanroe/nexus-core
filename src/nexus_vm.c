#ifndef FD_SETSIZE
#define FD_SETSIZE 1024
#endif
/*
 * NEXUS v18.0.0 -- NaN-Boxed Computed-Goto Bytecode VM + Native x86_64 Int64/SSE2 JIT + Mark-Sweep GC
 * Multi-Threaded HTTP/1.1 Server, Native HTTP Client, Dynamic DLL/SO FFI, nexus_modules/ Resolver, Win64 + POSIX.
 */
#define _CRT_SECURE_NO_WARNINGS
#ifdef _WIN32
#include <winsock2.h>
#include <windows.h>
#include <winhttp.h>
static int nx_cpu_cores(void) {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors > 0 ? (int)si.dwNumberOfProcessors : 1;
}
typedef SOCKET nx_sock_t;
#define NX_BAD_SOCK INVALID_SOCKET
#define nx_close_sock closesocket
typedef CRITICAL_SECTION nx_mutex_t;
#define nx_mutex_init(m) InitializeCriticalSection(m)
#define nx_lock(m) EnterCriticalSection(m)
#define nx_unlock(m) LeaveCriticalSection(m)
#define nx_sleep_ms(ms) Sleep((DWORD)(ms))
#include <direct.h>
static double nx_tick_ms(void) {
    static LARGE_INTEGER freq;
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
}
#define nx_strdup _strdup
#define nx_popen _popen
#define nx_pclose _pclose
#define nx_mkdir(p) _mkdir(p)
#else
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#define nx_popen popen
#define nx_pclose pclose
#define nx_mkdir(p) mkdir(p, 0755)
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>


#include <sys/mman.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
typedef int nx_sock_t;
#define NX_BAD_SOCK (-1)
#define nx_close_sock close
typedef pthread_mutex_t nx_mutex_t;
#define nx_mutex_init(m) pthread_mutex_init(m, NULL)
#define nx_lock(m) pthread_mutex_lock(m)
#define nx_unlock(m) pthread_mutex_unlock(m)
static void nx_sleep_ms(int ms) { struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L }; nanosleep(&ts, NULL); }
static double nx_tick_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6; }
#define nx_strdup strdup
static int nx_cpu_cores(void) {
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
}
#endif

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>
#include <ctype.h>
#ifdef _WIN32
#include <io.h>
#else
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <sys/select.h>
#include <sys/time.h>
#include <netdb.h>
#include <sys/mman.h>
#include <dirent.h>
#include <sys/stat.h>
#endif
#include <stddef.h>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#if defined(__GNUC__) || defined(__clang__)
static double tensor_dot_avx2(const double *a, const double *b, size_t n);
#endif
static int nx_has_avx2_fma(void) {
    static int cached = -1;
    if (cached < 0) {
#if defined(__GNUC__) || defined(__clang__)
        cached = (__builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma")) ? 1 : 0;
#else
        cached = 0;
#endif
    }
    return cached;
}
#else
static int nx_has_avx2_fma(void) { return 0; }
#endif
#include <time.h>


static nx_mutex_t g_vm_lock;

typedef uint64_t Val;
#define SIGN_BIT  0x8000000000000000ULL
#define QNAN      0x7ffc000000000000ULL
#define VAL_NIL   (QNAN | 1ULL)
#define VAL_FALSE (QNAN | 2ULL)
#define VAL_TRUE  (QNAN | 3ULL)

static inline Val num_val(double d) { Val v; memcpy(&v, &d, 8); return v; }
static inline double as_num(Val v)  { double d; memcpy(&d, &v, 8); return d; }
#define BOOL_VAL(b) ((b) ? VAL_TRUE : VAL_FALSE)
#define OBJ_VAL(o)  (SIGN_BIT | QNAN | (uint64_t)(uintptr_t)(o))
#define IS_NUM(v)   (((v) & QNAN) != QNAN)
#define IS_NIL(v)   ((v) == VAL_NIL)
#define IS_BOOL(v)  (((v) | 1ULL) == VAL_TRUE)
#define IS_OBJ(v)   (((v) & (SIGN_BIT | QNAN)) == (SIGN_BIT | QNAN))
#define AS_BOOL(v)  ((v) == VAL_TRUE)
#define AS_OBJ(v)   ((Obj *)(uintptr_t)((v) & ~(SIGN_BIT | QNAN)))

static inline bool is_truthy(Val v) {
    if (v == VAL_NIL || v == VAL_FALSE) return false;
    if (IS_NUM(v)) return as_num(v) != 0.0;
    return true;
}

typedef enum {
    OBJ_STR, OBJ_LIST, OBJ_MAP, OBJ_FN, OBJ_UPVAL,
    OBJ_CLOSURE, OBJ_CLASS, OBJ_INST, OBJ_BOUND, OBJ_NATIVE, OBJ_HANDLE, OBJ_TENSOR, OBJ_BYTES,
    OBJ_TASK, OBJ_CHAN
} ObjKind;

typedef struct Obj { ObjKind kind; bool marked; struct Obj *next; } Obj;
typedef struct { Obj h; size_t len; uint32_t hash; char *chars; } ObjStr;
typedef struct { Obj h; size_t len, cap; Val *items; } ObjList;
typedef struct { Obj h; size_t len, cap; ObjStr **keys; Val *vals;  uint32_t ver; } ObjMap;
typedef struct { uint8_t *code; int *lines; size_t len, cap; Val *consts; size_t clen, ccap; } Chunk;
struct ObjClass;
typedef struct {
    ObjMap *map;
    ObjStr *key;
    uint32_t ver;
    size_t slot;
    struct ObjClass *klass;
    Val method;
} PropIC;
#define NX_IC_SLOTS 64
typedef struct { Obj h; ObjStr *name; int arity, upval_cnt; Chunk chunk; int jit_state; uint8_t jit_tmask; void *jit_code; uint64_t call_cnt; PropIC *ics; } ObjFn;
static uint64_t g_ic_hits = 0;
static uint64_t g_ic_misses = 0;
static double g_gc_last_pause_ms = 0.0;
typedef struct ObjUpval { Obj h; Val *loc; Val closed; struct ObjUpval *next; } ObjUpval;
struct ObjClass;
typedef struct { Obj h; ObjFn *fn; ObjUpval **upvals; int upval_cnt; struct ObjClass *super_class; } ObjClosure;
typedef struct ObjClass { Obj h; ObjStr *name; ObjMap *methods; struct ObjClass *super; } ObjClass;
typedef struct { Obj h; ObjClass *klass; ObjMap *fields; } ObjInst;
typedef struct { Obj h; Val recv; ObjClosure *method; } ObjBound;
typedef Val (*NativeFn)(int argc, Val *argv);
typedef struct { Obj h; ObjStr *name; NativeFn fn; } ObjNative;
typedef struct { Obj h; void *ptr; } ObjHandle;
typedef struct { Obj h; size_t len; double *data; } ObjTensor;
typedef struct { Obj h; size_t len; uint8_t *data; } ObjBytes;
typedef struct {
    Obj h;
    Val fn_val;
    Val args[4];
    int argc;
    int jit_mode;
    void *jit_code;
    int64_t ia[4];
    double fa[4];
    double *tptrs[4];
    uint64_t tlens[4];
    Val result;
    bool done;
    bool joined;
#ifdef _WIN32
    HANDLE th;
#else
    pthread_t th;
    bool has_th;
#endif
} ObjTask;
typedef struct {
    Obj h;
    Val *buf;
    size_t cap, head, tail, count;
    nx_mutex_t mu;
#ifdef _WIN32
    HANDLE sem;
#else
    pthread_cond_t cv;
#endif
} ObjChan;
#define AS_TENSOR(v) ((ObjTensor *)AS_OBJ(v))
#define AS_BYTES(v)  ((ObjBytes *)AS_OBJ(v))
#define AS_TASK(v)   ((ObjTask *)AS_OBJ(v))
#define AS_CHAN(v)   ((ObjChan *)AS_OBJ(v))

#define IS_KIND(v, k) (IS_OBJ(v) && AS_OBJ(v)->kind == (k))
#define AS_STR(v)     ((ObjStr *)AS_OBJ(v))
#define AS_LIST(v)    ((ObjList *)AS_OBJ(v))
#define AS_MAP(v)     ((ObjMap *)AS_OBJ(v))
#define AS_FN(v)      ((ObjFn *)AS_OBJ(v))
#define AS_CLOSURE(v) ((ObjClosure *)AS_OBJ(v))
#define AS_CLASS(v)   ((ObjClass *)AS_OBJ(v))
#define AS_INST(v)    ((ObjInst *)AS_OBJ(v))
#define AS_BOUND(v)   ((ObjBound *)AS_OBJ(v))
#define AS_NATIVE(v)  ((ObjNative *)AS_OBJ(v))
#define AS_HANDLE(v)  ((ObjHandle *)AS_OBJ(v))

typedef enum {
    OP_CONST, OP_NIL, OP_TRUE, OP_FALSE, OP_POP, OP_DUP, OP_DUP2,
    OP_GET_LOCAL, OP_SET_LOCAL, OP_INC_LOCAL,
    OP_GET_UPVAL, OP_SET_UPVAL, OP_CLOSE_UPVAL,
    OP_GET_GLOBAL, OP_SET_GLOBAL,
    OP_GET_PROP, OP_SET_PROP, OP_GET_IDX, OP_SET_IDX, OP_LEN, OP_ITER_KEYS,
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_BIT_AND, OP_BIT_OR, OP_BIT_XOR, OP_SHL, OP_SHR, OP_NEG, OP_NOT,
    OP_EQ, OP_NEQ, OP_LT, OP_LTE, OP_GT, OP_GTE, OP_IN,
    OP_JMP, OP_JMP_FALSE, OP_JMP_TRUE, OP_LOOP,
    OP_CALL, OP_CLOSURE, OP_RETURN,
    OP_BUILD_LIST, OP_BUILD_MAP, OP_CLASS, OP_INHERIT, OP_METHOD, OP_GET_SUPER,
    OP_TRY_PUSH, OP_TRY_POP, OP_THROW, OP_HALT
} OpCode;

#define STACK_MAX 65536
#define FRAMES_MAX 2048
#define TRIES_MAX 256

typedef struct { ObjClosure *cl; uint8_t *ip; Val *bp; } CallFrame;
typedef struct { int frame_idx; int sp_idx; uint8_t *catch_ip; } TryHandler;

typedef struct {
    Val stack[STACK_MAX];
    Val *sp;
    CallFrame frames[FRAMES_MAX];
    int frame_cnt;
    TryHandler tries[TRIES_MAX];
    int try_cnt;
    ObjMap *globals;
    ObjList *cli_args;
    ObjUpval *open_upvals;
    Obj *objs;
    size_t live_objs, next_gc, gc_collections, gc_freed;
    int gc_lock;
    bool has_error;
    Val exc_val;
    int gw, gh;
    uint32_t *gfb;
    float *gzb;
} VM;

static VM vm;

static uint32_t fnv1a(const char *s, size_t len) {
    uint32_t h = 2166136261U;
    for (size_t i = 0; i < len; i++) { h ^= (uint8_t)s[i]; h *= 16777619U; }
    return h;
}
static bool str_eq(const ObjStr *a, const ObjStr *b) {
    return a == b || (a->len == b->len && a->hash == b->hash && memcmp(a->chars, b->chars, a->len) == 0);
}
static bool val_eq(Val a, Val b) {
    if (IS_NUM(a) && IS_NUM(b)) return as_num(a) == as_num(b);
    if (a == b) return true;
    if (IS_KIND(a, OBJ_STR) && IS_KIND(b, OBJ_STR)) return str_eq(AS_STR(a), AS_STR(b));
    return false;
}

static void mark_obj(Obj *o);
static void mark_val(Val v) { if (IS_OBJ(v)) mark_obj(AS_OBJ(v)); }

static void mark_obj(Obj *o) {
    if (!o || o->marked) return;
    o->marked = true;
    switch (o->kind) {
        case OBJ_LIST: {
            ObjList *l = (ObjList *)o;
            for (size_t i = 0; i < l->len; i++) mark_val(l->items[i]);
            break;
        }
        case OBJ_MAP: {
            ObjMap *m = (ObjMap *)o;
            for (size_t i = 0; i < m->cap; i++) {
                if (m->keys[i]) { mark_obj((Obj *)m->keys[i]); mark_val(m->vals[i]); }
            }
            break;
        }
        case OBJ_FN: { 
            ObjFn *f = (ObjFn *)o;
            mark_obj((Obj *)f->name);
            for (size_t i = 0; i < f->chunk.clen; i++) mark_val(f->chunk.consts[i]);
            break;
        }
        case OBJ_UPVAL: mark_val(((ObjUpval *)o)->closed); break;
        case OBJ_CLOSURE: {
            ObjClosure *c = (ObjClosure *)o;
            mark_obj((Obj *)c->fn);
            mark_obj((Obj *)c->super_class);
            for (int i = 0; i < c->upval_cnt; i++) mark_obj((Obj *)c->upvals[i]);
            break;
        }
        case OBJ_CLASS: {
            ObjClass *k = (ObjClass *)o;
            mark_obj((Obj *)k->name);
            mark_obj((Obj *)k->methods);
            mark_obj((Obj *)k->super);
            break;
        }
        case OBJ_TASK: {
            ObjTask *t = (ObjTask *)o;
            mark_val(t->fn_val);
            mark_val(t->result);
            for (int i = 0; i < t->argc; i++) mark_val(t->args[i]);
            break;
        }
        case OBJ_CHAN: {
            ObjChan *ch = (ObjChan *)o;
            for (size_t i = 0; i < ch->count; i++) mark_val(ch->buf[(ch->head + i) % ch->cap]);
            break;
        }
        case OBJ_INST: {
            ObjInst *in = (ObjInst *)o;
            mark_obj((Obj *)in->klass);
            mark_obj((Obj *)in->fields);
            break;
        }
        case OBJ_BOUND: {
            ObjBound *b = (ObjBound *)o;
            mark_val(b->recv);
            mark_obj((Obj *)b->method);
            break;
        }
        case OBJ_NATIVE: mark_obj((Obj *)((ObjNative *)o)->name); break;
        default: break;
    }
}

static void free_obj(Obj *o) {
    switch (o->kind) {
        case OBJ_STR:  free(((ObjStr *)o)->chars); break;
        case OBJ_LIST: free(((ObjList *)o)->items); break;
        case OBJ_MAP:  free(((ObjMap *)o)->keys); free(((ObjMap *)o)->vals); break;
        case OBJ_FN: { free(((ObjFn *)o)->ics); ((ObjFn *)o)->ics = NULL; 
            ObjFn *f = (ObjFn *)o;
            free(f->chunk.code);
            free(f->chunk.lines);
            free(f->chunk.consts);
            break;
        }
        case OBJ_CLOSURE: free(((ObjClosure *)o)->upvals); break;
        case OBJ_TENSOR:  free(((ObjTensor *)o)->data); break;
        case OBJ_BYTES:   free(((ObjBytes *)o)->data); break;
        case OBJ_TASK: {
            ObjTask *t = (ObjTask *)o;
#ifdef _WIN32
            if (t->th) { WaitForSingleObject(t->th, INFINITE); CloseHandle(t->th); }
#else
            if (t->has_th && !t->joined) pthread_join(t->th, NULL);
#endif
            break;
        }
        case OBJ_CHAN: {
            ObjChan *ch = (ObjChan *)o;
            free(ch->buf);
#ifdef _WIN32
            if (ch->sem) CloseHandle(ch->sem);
            DeleteCriticalSection(&ch->mu);
#else
            pthread_cond_destroy(&ch->cv);
            pthread_mutex_destroy(&ch->mu);
#endif
            break;
        }
        default: break;
    }
    free(o);
}

static size_t gc_collect_now_impl(void);
static size_t gc_collect_now(void) {
    double _t0 = (double)nx_tick_ms();
    for (Obj *_o = vm.objs; _o; _o = _o->next) {
        if (_o->kind == OBJ_FN && ((ObjFn *)_o)->ics) {
            memset(((ObjFn *)_o)->ics, 0, NX_IC_SLOTS * sizeof(PropIC));
        }
    }
    size_t _freed = gc_collect_now_impl();
    g_gc_last_pause_ms = (double)nx_tick_ms() - _t0;
    return _freed;
}
static void wal_mark_roots(void);
static size_t gc_collect_now_impl(void) {
    vm.gc_collections++;
    for (Val *p = vm.stack; p < vm.sp; p++) mark_val(*p);
    for (int i = 0; i < vm.frame_cnt; i++) mark_obj((Obj *)vm.frames[i].cl);
    for (ObjUpval *u = vm.open_upvals; u; u = u->next) mark_obj((Obj *)u);
    mark_obj((Obj *)vm.globals);
    mark_obj((Obj *)vm.cli_args);
    mark_val(vm.exc_val);
    wal_mark_roots();

    size_t freed = 0;
    Obj **pp = &vm.objs;
    while (*pp) {
        Obj *cur = *pp;
        if (cur->marked) {
            cur->marked = false;
            pp = &cur->next;
        } else {
            *pp = cur->next;
            free_obj(cur);
            if (vm.live_objs > 0) vm.live_objs--;
            freed++;
            vm.gc_freed++;
        }
    }
    vm.next_gc = vm.live_objs * 2;
    if (vm.next_gc < 128) vm.next_gc = 128;
    return freed;
}

static Obj *alloc_obj(size_t sz, ObjKind kind) {
    if (vm.gc_lock == 0 && vm.live_objs >= vm.next_gc) gc_collect_now();
    Obj *o = (Obj *)calloc(1, sz);
    o->kind = kind;
    o->next = vm.objs;
    vm.objs = o;
    vm.live_objs++;
    return o;
}

static ObjStr *new_str(const char *s, size_t len) {
    ObjStr *st = (ObjStr *)alloc_obj(sizeof(ObjStr), OBJ_STR);
    st->len = len;
    st->hash = fnv1a(s, len);
    st->chars = (char *)malloc(len + 1);
    if (len) memcpy(st->chars, s, len);
    st->chars[len] = '\0';
    return st;
}
static ObjStr *cstr(const char *s) { return new_str(s, strlen(s)); }

static ObjList *new_list(size_t cap) {
    ObjList *l = (ObjList *)alloc_obj(sizeof(ObjList), OBJ_LIST);
    l->cap = cap < 4 ? 4 : cap;
    l->items = (Val *)malloc(l->cap * sizeof(Val));
    return l;
}
static void list_push(ObjList *l, Val v) {
    if (l->len >= l->cap) { l->cap *= 2; l->items = (Val *)realloc(l->items, l->cap * sizeof(Val)); }
    l->items[l->len++] = v;
}

static ObjMap *new_map(void) {
    ObjMap *m = (ObjMap *)alloc_obj(sizeof(ObjMap), OBJ_MAP);
    m->cap = 8;
    m->keys = (ObjStr **)calloc(m->cap, sizeof(ObjStr *));
    m->vals = (Val *)calloc(m->cap, sizeof(Val));
    return m;
}
static void map_grow(ObjMap *m) {
    size_t ncap = m->cap * 2;
    ObjStr **nk = (ObjStr **)calloc(ncap, sizeof(ObjStr *));
    Val *nv = (Val *)calloc(ncap, sizeof(Val));
    for (size_t i = 0; i < m->cap; i++) {
        if (!m->keys[i]) continue;
        size_t idx = m->keys[i]->hash & (ncap - 1);
        while (nk[idx]) idx = (idx + 1) & (ncap - 1);
        nk[idx] = m->keys[i];
        nv[idx] = m->vals[i];
    }
    free(m->keys);
    free(m->vals);
    m->keys = nk;
    m->vals = nv;
    m->cap = ncap;
}
static void map_set_impl(ObjMap *m, ObjStr *k, Val v);
static void map_set(ObjMap *m, ObjStr *k, Val v) { size_t _ol = m->len, _oc = m->cap; map_set_impl(m, k, v); if (m->len != _ol || m->cap != _oc) m->ver++; }
static void map_set_impl(ObjMap *m, ObjStr *k, Val v) {
    if ((m->len + 1) * 4 >= m->cap * 3) map_grow(m);
    size_t idx = k->hash & (m->cap - 1);
    while (m->keys[idx]) {
        if (str_eq(m->keys[idx], k)) { m->vals[idx] = v; return; }
        idx = (idx + 1) & (m->cap - 1);
    }
    m->keys[idx] = k;
    m->vals[idx] = v;
    m->len++;
}
static bool map_get(const ObjMap *m, const ObjStr *k, Val *out) {
    size_t idx = k->hash & (m->cap - 1);
    while (m->keys[idx]) {
        if (str_eq(m->keys[idx], k)) { *out = m->vals[idx]; return true; }
        idx = (idx + 1) & (m->cap - 1);
    }
    return false;
}

static ObjFn *new_fn(ObjStr *name) {
    ObjFn *f = (ObjFn *)alloc_obj(sizeof(ObjFn), OBJ_FN);
    f->name = name;
    return f;
}
static ObjClosure *new_closure(ObjFn *fn) {
    ObjClosure *c = (ObjClosure *)alloc_obj(sizeof(ObjClosure), OBJ_CLOSURE);
    c->fn = fn;
    c->upval_cnt = fn->upval_cnt;
    if (c->upval_cnt > 0) c->upvals = (ObjUpval **)calloc((size_t)c->upval_cnt, sizeof(ObjUpval *));
    return c;
}
static ObjClass *new_class(ObjStr *name) {
    vm.gc_lock++;
    ObjClass *k = (ObjClass *)alloc_obj(sizeof(ObjClass), OBJ_CLASS);
    k->name = name;
    k->methods = new_map();
    vm.gc_lock--;
    return k;
}
static ObjInst *new_inst(ObjClass *k) {
    vm.gc_lock++;
    ObjInst *in = (ObjInst *)alloc_obj(sizeof(ObjInst), OBJ_INST);
    in->klass = k;
    in->fields = new_map();
    vm.gc_lock--;
    return in;
}
static ObjTensor *new_tensor(size_t len, double fill) {
    ObjTensor *t = (ObjTensor *)alloc_obj(sizeof(ObjTensor), OBJ_TENSOR);
    t->len = len;
    t->data = (double *)calloc(len ? len : 1, sizeof(double));
    if (fill != 0.0) { for (size_t i = 0; i < len; i++) t->data[i] = fill; }
    return t;
}
static ObjBytes *new_bytes(size_t len) {
    ObjBytes *b = (ObjBytes *)alloc_obj(sizeof(ObjBytes), OBJ_BYTES);
    b->len = len;
    b->data = (uint8_t *)calloc(len ? len : 1, 1);
    return b;
}
static bool map_del(ObjMap *m, const ObjStr *k) {
    size_t mask = m->cap - 1, idx = k->hash & mask;
    while (m->keys[idx]) {
        if (str_eq(m->keys[idx], k)) {
            m->keys[idx] = NULL; m->vals[idx] = VAL_NIL; m->len--;
            size_t nxt = (idx + 1) & mask;
            while (m->keys[nxt]) {
                ObjStr *rk = m->keys[nxt]; Val rv = m->vals[nxt];
                m->keys[nxt] = NULL; m->vals[nxt] = VAL_NIL; m->len--;
                map_set(m, rk, rv);
                nxt = (nxt + 1) & mask;
            }
            return true;
        }
        idx = (idx + 1) & mask;
    }
    return false;
}

typedef struct { char *buf; size_t len, cap; } SB;
static void sb_init(SB *s, size_t cap) { s->cap = cap < 64 ? 64 : cap; s->len = 0; s->buf = (char *)malloc(s->cap); s->buf[0] = '\0'; }
static void sb_add(SB *s, const char *p, size_t n) {
    if (s->len + n + 1 > s->cap) { while (s->len + n + 1 > s->cap) s->cap *= 2; s->buf = (char *)realloc(s->buf, s->cap); }
    memcpy(s->buf + s->len, p, n);
    s->len += n;
    s->buf[s->len] = '\0';
}
static void sb_cstr(SB *s, const char *p) { sb_add(s, p, strlen(p)); }

static void fmt_val(SB *s, Val v, int depth, bool json_mode) {
    if (depth > 12) { sb_cstr(s, json_mode ? "null" : "..."); return; }
    if (IS_NIL(v))  { sb_cstr(s, json_mode ? "null" : "nil"); return; }
    if (IS_BOOL(v)) { sb_cstr(s, AS_BOOL(v) ? "true" : "false"); return; }
    if (IS_NUM(v)) {
        double d = as_num(v);
        char nb[64];
        if (isfinite(d) && floor(d) == d && fabs(d) < 9007199254740992.0) snprintf(nb, sizeof(nb), "%.0f", d);
        else snprintf(nb, sizeof(nb), "%.6g", d);
        sb_cstr(s, nb);
        return;
    }
    Obj *o = AS_OBJ(v);
    if (o->kind == OBJ_STR) {
        ObjStr *st = (ObjStr *)o;
        if (!json_mode && depth == 0) { sb_add(s, st->chars, st->len); return; }
        sb_cstr(s, "\"");
        for (size_t i = 0; i < st->len; i++) {
            char c = st->chars[i];
            if (c == '"') sb_cstr(s, "\\\"");
            else if (c == '\\') sb_cstr(s, "\\\\");
            else if (c == '\n') sb_cstr(s, "\\n");
            else if (c == '\r') sb_cstr(s, "\\r");
            else if (c == '\t') sb_cstr(s, "\\t");
            else sb_add(s, &c, 1);
        }
        sb_cstr(s, "\"");
        return;
    }
    if (o->kind == OBJ_LIST) {
        ObjList *l = (ObjList *)o;
        sb_cstr(s, "[");
        for (size_t i = 0; i < l->len; i++) {
            if (i) sb_cstr(s, json_mode ? "," : ", ");
            fmt_val(s, l->items[i], depth + 1, json_mode);
        }
        sb_cstr(s, "]");
        return;
    }
    if (o->kind == OBJ_MAP || o->kind == OBJ_INST) {
        ObjMap *m = (o->kind == OBJ_MAP) ? (ObjMap *)o : ((ObjInst *)o)->fields;
        sb_cstr(s, "{");
        bool first = true;
        for (size_t i = 0; i < m->cap; i++) {
            if (!m->keys[i]) continue;
            if (!first) sb_cstr(s, json_mode ? "," : ", ");
            first = false;
            fmt_val(s, OBJ_VAL(m->keys[i]), 1, true);
            sb_cstr(s, json_mode ? ":" : ": ");
            fmt_val(s, m->vals[i], depth + 1, json_mode);
        }
        sb_cstr(s, "}");
        return;
    }
    if (o->kind == OBJ_CLOSURE) { sb_cstr(s, "<fn "); sb_cstr(s, ((ObjClosure *)o)->fn->name->chars); sb_cstr(s, ">"); return; }
    if (o->kind == OBJ_CLASS)   { sb_cstr(s, "<class "); sb_cstr(s, ((ObjClass *)o)->name->chars); sb_cstr(s, ">"); return; }
    if (o->kind == OBJ_TENSOR) {
        ObjTensor *t = (ObjTensor *)o;
        sb_cstr(s, "[");
        size_t lim = (!json_mode && t->len > 16) ? 16 : t->len;
        for (size_t i = 0; i < lim; i++) { if (i) sb_cstr(s, json_mode ? "," : ", "); fmt_val(s, num_val(t->data[i]), depth + 1, json_mode); }
        if (lim < t->len) sb_cstr(s, ", ...");
        sb_cstr(s, "]"); return;
    }
    if (o->kind == OBJ_BYTES) {
        char bb[64];
        snprintf(bb, sizeof(bb), json_mode ? "\"<bytes:%zu>\"" : "<bytes len=%zu>", ((ObjBytes *)o)->len);
        sb_cstr(s, bb);
        return;
    }
    sb_cstr(s, json_mode ? "null" : "<obj>");
}

static ObjStr *val_to_str(Val v) {
    if (IS_KIND(v, OBJ_STR)) return AS_STR(v);
    SB s; sb_init(&s, 64);
    fmt_val(&s, v, 0, false);
    ObjStr *r = new_str(s.buf, s.len);
    free(s.buf);
    return r;
}

static bool g_debug_mode = false;
#include "nexus_jit.h"
/* ==================== STAGE 5: INTERACTIVE STEP-THROUGH VM DEBUGGER (--debug / --bp) ==================== */
static const char *g_dbg_src = NULL;
static bool g_dbg_step = true;
static bool g_dbg_trace_only = false;
static int  g_dbg_last_line = -1;
static int  g_dbg_bps[64];
static int  g_dbg_bp_cnt = 0;

static bool dbg_has_bp(int ln) {
    for (int i = 0; i < g_dbg_bp_cnt; i++) { if (g_dbg_bps[i] == ln) return true; }
    return false;
}
static void dbg_add_bp(int ln) {
    if (ln > 0 && !dbg_has_bp(ln) && g_dbg_bp_cnt < 64) g_dbg_bps[g_dbg_bp_cnt++] = ln;
}
static void dbg_del_bp(int ln) {
    for (int i = 0; i < g_dbg_bp_cnt; i++) {
        if (g_dbg_bps[i] == ln) { g_dbg_bps[i] = g_dbg_bps[--g_dbg_bp_cnt]; return; }
    }
}
static void dbg_print_src_line(int target_ln) {
    if (!g_dbg_src || target_ln <= 0) return;
    const char *p = g_dbg_src;
    int cur = 1;
    while (*p && cur < target_ln) { if (*p == '\n') cur++; p++; }
    if (cur != target_ln) return;
    const char *e = p;
    while (*e && *e != '\n' && *e != '\r') e++;
    printf("  %4d | %.*s\n", target_ln, (int)(e - p), p);
}
static void dbg_print_globals(void) {
    vm.gc_lock++;
    ObjMap *gm = vm.globals;
    int shown = 0;
    for (size_t i = 0; i < gm->cap; i++) {
        if (!gm->keys[i]) continue;
        Val v = gm->vals[i];
        if (IS_KIND(v, OBJ_NATIVE) || IS_KIND(v, OBJ_CLOSURE) || IS_KIND(v, OBJ_CLASS)) continue;
        if (strncmp(gm->keys[i]->chars, "__", 2) == 0) continue;
        ObjStr *sv = val_to_str(v);
        printf("  [VAR] %s = %.*s\n", gm->keys[i]->chars, (int)(sv->len > 80 ? 80 : sv->len), sv->chars);
        if (++shown >= 24) break;
    }
    if (shown == 0) puts("  (no scalar/collection globals yet)");
    vm.gc_lock--;
}

static void dbg_hook(CallFrame *fr, uint8_t *cur_ip) {
    ObjFn *fn = fr->cl->fn;
    if (!fn || !fn->chunk.lines || cur_ip < fn->chunk.code) return;
    size_t off = (size_t)(cur_ip - fn->chunk.code);
    if (off >= fn->chunk.len) return;
    int ln = (int)fn->chunk.lines[off];
    if (ln <= 0 || ln == g_dbg_last_line) return;
    if (!g_dbg_step && !dbg_has_bp(ln)) return;
    g_dbg_last_line = ln;

    printf("[DBG] PAUSED fn=%s line=%d depth=%d\n", fn->name ? fn->name->chars : "<main>", ln, vm.frame_cnt);
    dbg_print_src_line(ln);
    fflush(stdout);

    if (g_dbg_trace_only) {
        dbg_print_globals();
        fflush(stdout);
        return;
    }

    char cmd[256];
    while (true) {
        printf("(nexus-dbg) ");
        fflush(stdout);
        if (!fgets(cmd, sizeof(cmd), stdin)) { g_dbg_step = false; return; }
        char *p = cmd;
        while (*p && isspace((unsigned char)*p)) p++;
        size_t clen = strlen(p);
        while (clen > 0 && isspace((unsigned char)p[clen - 1])) p[--clen] = '\0';
        if (clen == 0 || strcmp(p, "s") == 0 || strcmp(p, "step") == 0 || strcmp(p, "n") == 0) {
            g_dbg_step = true; return;
        } else if (strcmp(p, "c") == 0 || strcmp(p, "continue") == 0) {
            g_dbg_step = false; return;
        } else if (strncmp(p, "b ", 2) == 0 || strncmp(p, "break ", 6) == 0) {
            int bl = atoi(strchr(p, ' ') + 1);
            dbg_add_bp(bl);
            printf("  [BP] Breakpoint set at line %d\n", bl);
        } else if (strncmp(p, "d ", 2) == 0) {
            int bl = atoi(p + 2);
            dbg_del_bp(bl);
            printf("  [BP] Breakpoint cleared at line %d\n", bl);
        } else if (strcmp(p, "bt") == 0) {
            for (int fi = vm.frame_cnt - 1; fi >= 0; fi--) {
                CallFrame *cf = &vm.frames[fi];
                ObjFn *cfn = cf->cl ? cf->cl->fn : NULL;
                int cln = (fi == vm.frame_cnt - 1) ? ln : 0;
                if (fi < vm.frame_cnt - 1 && cfn && cfn->chunk.lines && cf->ip > cfn->chunk.code) {
                    size_t co = (size_t)(cf->ip - cfn->chunk.code - 1);
                    if (co < cfn->chunk.len) cln = (int)cfn->chunk.lines[co];
                }
                printf("  #%d %s (line %d)\n", vm.frame_cnt - 1 - fi, cfn && cfn->name ? cfn->name->chars : "<main>", cln);
            }
        } else if (strcmp(p, "g") == 0 || strcmp(p, "globals") == 0) {
            dbg_print_globals();
        } else if (strncmp(p, "p ", 2) == 0 || strncmp(p, "print ", 6) == 0) {
            const char *vn = strchr(p, ' ') + 1;
            vm.gc_lock++;
            Val gv = VAL_NIL;
            if (map_get(vm.globals, cstr(vn), &gv)) {
                ObjStr *sv = val_to_str(gv);
                printf("  %s = %s\n", vn, sv->chars);
            } else {
                printf("  %s = <not in globals>\n", vn);
            }
            vm.gc_lock--;
        } else if (strcmp(p, "l") == 0 || strcmp(p, "list") == 0) {
            for (int k = ln - 2; k <= ln + 2; k++) { if (k > 0) dbg_print_src_line(k); }
        } else if (strcmp(p, "q") == 0 || strcmp(p, "quit") == 0) {
            puts("[DBG] Session terminated.");
            exit(0);
        } else {
            puts("  Commands: s(tep), c(ontinue), b <line>, d <line>, bt, g(lobals), p <var>, l(ist), q(uit)");
        }
    }
}
static bool run_vm(int min_frame_depth);

static bool vm_call_sync(Val callee, int argc, Val *argv, Val *out_res) {
    int base_depth = vm.frame_cnt;
    Val *saved_sp = vm.sp;
    *vm.sp++ = callee;
    for (int i = 0; i < argc; i++) *vm.sp++ = argv[i];
    if (IS_KIND(callee, OBJ_NATIVE)) {
        Val r = AS_NATIVE(callee)->fn(argc, saved_sp + 1);
        vm.sp = saved_sp;
        if (out_res) *out_res = r;
        return !vm.has_error;
    }
    if (!IS_KIND(callee, OBJ_CLOSURE)) { vm.sp = saved_sp; return false; }
    ObjClosure *cl = AS_CLOSURE(callee);
    CallFrame *f = &vm.frames[vm.frame_cnt++];
    f->cl = cl;
    f->ip = cl->fn->chunk.code;
    f->bp = saved_sp;
    for (int i = argc; i < cl->fn->arity; i++) *vm.sp++ = VAL_NIL;
    bool ok = run_vm(base_depth);
    if (ok && out_res) *out_res = (vm.sp > saved_sp) ? vm.sp[-1] : VAL_NIL;
    vm.sp = saved_sp;
    return ok;
}

static Val bi_print(int argc, Val *argv) {
    SB s; sb_init(&s, 128);
    for (int i = 0; i < argc; i++) { if (i) sb_cstr(&s, " "); fmt_val(&s, argv[i], 0, false); }
    puts(s.buf);
    fflush(stdout);
    free(s.buf);
    return VAL_NIL;
}
static Val bi_assert(int argc, Val *argv) {
    if (argc < 1 || !is_truthy(argv[0])) {
        fprintf(stderr, "[ASSERT FAIL]\n");
        if (argc >= 2) { ObjStr *m = val_to_str(argv[1]); fprintf(stderr, "%s\n", m->chars); }
        vm.has_error = true;
    }
    return BOOL_VAL(!vm.has_error);
}
static Val bi_len(int argc, Val *argv) {
    if (argc < 1 || !IS_OBJ(argv[0])) return num_val(0);
    Obj *o = AS_OBJ(argv[0]);
    if (o->kind == OBJ_STR)  return num_val((double)((ObjStr *)o)->len);
    if (o->kind == OBJ_LIST) return num_val((double)((ObjList *)o)->len);
    if (o->kind == OBJ_MAP)  return num_val((double)((ObjMap *)o)->len);
    if (o->kind == OBJ_INST)   return num_val((double)((ObjInst *)o)->fields->len);
    if (o->kind == OBJ_TENSOR) return num_val((double)((ObjTensor *)o)->len);
    if (o->kind == OBJ_BYTES)  return num_val((double)((ObjBytes *)o)->len);
    return num_val(0);
}
static Val bi_type(int argc, Val *argv) {
    if (argc < 1 || IS_NIL(argv[0])) return OBJ_VAL(cstr("nil"));
    if (IS_BOOL(argv[0])) return OBJ_VAL(cstr("bool"));
    if (IS_NUM(argv[0]))  return OBJ_VAL(cstr("number"));
    switch (AS_OBJ(argv[0])->kind) {
        case OBJ_STR:     return OBJ_VAL(cstr("string"));
        case OBJ_LIST:    return OBJ_VAL(cstr("list"));
        case OBJ_MAP:     return OBJ_VAL(cstr("map"));
        case OBJ_CLOSURE: case OBJ_NATIVE: case OBJ_BOUND: return OBJ_VAL(cstr("fn"));
        case OBJ_CLASS:   return OBJ_VAL(cstr("class"));
        case OBJ_INST:    return OBJ_VAL(AS_INST(argv[0])->klass->name);
        case OBJ_HANDLE:  return OBJ_VAL(cstr("handle"));
        case OBJ_TENSOR:  return OBJ_VAL(cstr("tensor"));
        case OBJ_BYTES:   return OBJ_VAL(cstr("bytes"));
        case OBJ_TASK:    return OBJ_VAL(cstr("task"));
        case OBJ_CHAN:    return OBJ_VAL(cstr("channel"));
        default:          return OBJ_VAL(cstr("object"));
    }
}
static Val bi_int(int argc, Val *argv)   { return argc ? (IS_NUM(argv[0]) ? num_val((double)(int64_t)as_num(argv[0])) : (IS_KIND(argv[0], OBJ_STR) ? num_val((double)strtoll(AS_STR(argv[0])->chars, NULL, 10)) : num_val(0))) : num_val(0); }
static Val bi_float(int argc, Val *argv) { return argc ? (IS_NUM(argv[0]) ? argv[0] : (IS_KIND(argv[0], OBJ_STR) ? num_val(strtod(AS_STR(argv[0])->chars, NULL)) : num_val(0))) : num_val(0); }
static Val bi_str(int argc, Val *argv)   { return argc ? OBJ_VAL(val_to_str(argv[0])) : OBJ_VAL(cstr("")); }
static Val bi_push(int argc, Val *argv)  { if (argc >= 2 && IS_KIND(argv[0], OBJ_LIST)) list_push(AS_LIST(argv[0]), argv[1]); return argc ? argv[0] : VAL_NIL; }
static Val bi_pop(int argc, Val *argv)   { if (argc >= 1 && IS_KIND(argv[0], OBJ_LIST) && AS_LIST(argv[0])->len > 0) return AS_LIST(argv[0])->items[--AS_LIST(argv[0])->len]; return VAL_NIL; }
static Val bi_keys(int argc, Val *argv)  {
    vm.gc_lock++;
    ObjList *out = new_list(8);
    if (argc >= 1 && (IS_KIND(argv[0], OBJ_MAP) || IS_KIND(argv[0], OBJ_INST))) {
        ObjMap *m = IS_KIND(argv[0], OBJ_MAP) ? AS_MAP(argv[0]) : AS_INST(argv[0])->fields;
        for (size_t i = 0; i < m->cap; i++) { if (m->keys[i]) list_push(out, OBJ_VAL(m->keys[i])); }
    }
    vm.gc_lock--;
    return OBJ_VAL(out);
}
static Val bi_range(int argc, Val *argv) {
    int64_t a = 0, b = argc >= 1 && IS_NUM(argv[0]) ? (int64_t)as_num(argv[0]) : 0;
    if (argc >= 2 && IS_NUM(argv[1])) { a = b; b = (int64_t)as_num(argv[1]); }
    vm.gc_lock++;
    ObjList *l = new_list((size_t)(b > a ? b - a : 4));
    for (int64_t i = a; i < b; i++) list_push(l, num_val((double)i));
    vm.gc_lock--;
    return OBJ_VAL(l);
}
static Val bi_cli_args(int argc, Val *argv) { (void)argc; (void)argv; return OBJ_VAL(vm.cli_args); }
static Val bi_time_ms(int argc, Val *argv)  { (void)argc; (void)argv; return num_val(nx_tick_ms()); }
static Val bi_gc_collect(int argc, Val *argv) { (void)argc; (void)argv; return num_val((double)gc_collect_now()); }
static Val bi_gc_stats(int argc, Val *argv) {
    (void)argc; (void)argv;
    printf("[GC] live=%zu collections=%zu freed=%zu\n", vm.live_objs, vm.gc_collections, vm.gc_freed);
    fflush(stdout);
    return num_val((double)vm.live_objs);
}

static Val bi_sqrt(int argc, Val *argv)  { return num_val(argc && IS_NUM(argv[0]) ? sqrt(as_num(argv[0])) : 0.0); }
static Val bi_sin(int argc, Val *argv)   { return num_val(argc && IS_NUM(argv[0]) ? sin(as_num(argv[0])) : 0.0); }
static Val bi_cos(int argc, Val *argv)   { return num_val(argc && IS_NUM(argv[0]) ? cos(as_num(argv[0])) : 0.0); }
static Val bi_abs(int argc, Val *argv)   { return num_val(argc && IS_NUM(argv[0]) ? fabs(as_num(argv[0])) : 0.0); }
static Val bi_floor(int argc, Val *argv) { return num_val(argc && IS_NUM(argv[0]) ? floor(as_num(argv[0])) : 0.0); }
static Val bi_ceil(int argc, Val *argv)  { return num_val(argc && IS_NUM(argv[0]) ? ceil(as_num(argv[0])) : 0.0); }
static Val bi_exp(int argc, Val *argv)   { return num_val(argc && IS_NUM(argv[0]) ? exp(as_num(argv[0])) : 0.0); }
static Val bi_ln(int argc, Val *argv)    { return num_val(argc && IS_NUM(argv[0]) ? log(as_num(argv[0])) : 0.0); }
static Val bi_pow(int argc, Val *argv)   { return num_val(argc >= 2 ? pow(as_num(argv[0]), as_num(argv[1])) : 0.0); }

static Val bi_str_contains(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    return BOOL_VAL(strstr(val_to_str(argv[0])->chars, val_to_str(argv[1])->chars) != NULL);
}
static Val bi_str_starts(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    ObjStr *a = val_to_str(argv[0]), *b = val_to_str(argv[1]);
    return BOOL_VAL(a->len >= b->len && memcmp(a->chars, b->chars, b->len) == 0);
}
static Val bi_str_trim(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]);
    size_t a = 0, b = s->len;
    while (a < b && isspace((unsigned char)s->chars[a])) a++;
    while (b > a && isspace((unsigned char)s->chars[b - 1])) b--;
    return OBJ_VAL(new_str(s->chars + a, b - a));
}
static Val bi_str_upper(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]);
    ObjStr *r = new_str(s->chars, s->len);
    for (size_t i = 0; i < r->len; i++) r->chars[i] = (char)toupper((unsigned char)r->chars[i]);
    r->hash = fnv1a(r->chars, r->len);
    return OBJ_VAL(r);
}
static Val bi_str_lower(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]);
    ObjStr *r = new_str(s->chars, s->len);
    for (size_t i = 0; i < r->len; i++) r->chars[i] = (char)tolower((unsigned char)r->chars[i]);
    r->hash = fnv1a(r->chars, r->len);
    return OBJ_VAL(r);
}
static Val bi_str_sub(int argc, Val *argv) {
    if (argc < 3) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]);
    int64_t a = (int64_t)as_num(argv[1]);
    int64_t b = (int64_t)as_num(argv[2]);
    if (a < 0) a = 0;
    if ((size_t)a > s->len) a = (int64_t)s->len;
    if (b < a) b = a;
    if ((size_t)b > s->len) b = (int64_t)s->len;
    return OBJ_VAL(new_str(s->chars + a, (size_t)(b - a)));
}
static Val bi_str_split(int argc, Val *argv) {
    vm.gc_lock++;
    ObjList *out = new_list(8);
    if (argc >= 2) {
        ObjStr *s = val_to_str(argv[0]), *d = val_to_str(argv[1]);
        const char *p = s->chars, *end = s->chars + s->len;
        if (d->len > 0) {
            const char *f;
            while ((f = strstr(p, d->chars)) != NULL) { list_push(out, OBJ_VAL(new_str(p, (size_t)(f - p)))); p = f + d->len; }
        }
        list_push(out, OBJ_VAL(new_str(p, (size_t)(end - p))));
    }
    vm.gc_lock--;
    return OBJ_VAL(out);
}
static Val bi_str_join(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_LIST)) return OBJ_VAL(cstr(""));
    ObjList *l = AS_LIST(argv[0]);
    ObjStr *sep = val_to_str(argv[1]);
    SB sb; sb_init(&sb, 128);
    for (size_t i = 0; i < l->len; i++) { if (i) sb_add(&sb, sep->chars, sep->len); fmt_val(&sb, l->items[i], 0, false); }
    ObjStr *r = new_str(sb.buf, sb.len);
    free(sb.buf);
    return OBJ_VAL(r);
}
static Val bi_str_replace(int argc, Val *argv) {
    if (argc < 3) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]), *o = val_to_str(argv[1]), *rep = val_to_str(argv[2]);
    if (o->len == 0) return OBJ_VAL(s);
    SB sb; sb_init(&sb, s->len + 32);
    const char *p = s->chars, *f;
    while ((f = strstr(p, o->chars)) != NULL) { sb_add(&sb, p, (size_t)(f - p)); sb_add(&sb, rep->chars, rep->len); p = f + o->len; }
    sb_cstr(&sb, p);
    ObjStr *r = new_str(sb.buf, sb.len);
    free(sb.buf);
    return OBJ_VAL(r);
}

static void jws(const char **p) { while (**p && isspace((unsigned char)**p)) (*p)++; }
static ObjStr *jstr(const char **p) {
    if (**p == '"') (*p)++;
    SB sb; sb_init(&sb, 32);
    while (**p && **p != '"') {
        if (**p == '\\' && (*p)[1]) {
            (*p)++;
            char c = **p;
            if (c == 'n') c = '\n'; else if (c == 'r') c = '\r'; else if (c == 't') c = '\t';
            sb_add(&sb, &c, 1);
            (*p)++;
        } else {
            sb_add(&sb, *p, 1);
            (*p)++;
        }
    }
    if (**p == '"') (*p)++;
    ObjStr *r = new_str(sb.buf, sb.len);
    free(sb.buf);
    return r;
}
static Val jval(const char **p) {
    jws(p);
    char c = **p;
    if (!c) return VAL_NIL;
    if (c == '"') return OBJ_VAL(jstr(p));
    if (c == '{') {
        (*p)++;
        ObjMap *m = new_map();
        jws(p);
        while (**p && **p != '}') {
            ObjStr *k = jstr(p);
            jws(p);
            if (**p == ':') (*p)++;
            map_set(m, k, jval(p));
            jws(p);
            if (**p == ',') (*p)++;
            jws(p);
        }
        if (**p == '}') (*p)++;
        return OBJ_VAL(m);
    }
    if (c == '[') {
        (*p)++;
        ObjList *l = new_list(8);
        jws(p);
        while (**p && **p != ']') {
            list_push(l, jval(p));
            jws(p);
            if (**p == ',') (*p)++;
            jws(p);
        }
        if (**p == ']') (*p)++;
        return OBJ_VAL(l);
    }
    if (strncmp(*p, "true", 4) == 0)  { *p += 4; return VAL_TRUE; }
    if (strncmp(*p, "false", 5) == 0) { *p += 5; return VAL_FALSE; }
    if (strncmp(*p, "null", 4) == 0)  { *p += 4; return VAL_NIL; }
    char *end = NULL;
    double d = strtod(*p, &end);
    if (end != *p) { *p = end; return num_val(d); }
    return VAL_NIL;
}
static Val bi_json_stringify(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr("null"));
    SB sb; sb_init(&sb, 128);
    fmt_val(&sb, argv[0], 0, true);
    ObjStr *r = new_str(sb.buf, sb.len);
    free(sb.buf);
    return OBJ_VAL(r);
}
static Val bi_json_parse(int argc, Val *argv) {
    if (argc >= 1) {
        ObjStr *js_chk = val_to_str(argv[0]);
        int jdepth = 0; bool jin_s = false;
        for (size_t ji = 0; ji < js_chk->len; ji++) {
            char jc = js_chk->chars[ji];
            if (jin_s) { if (jc == '\\' && ji + 1 < js_chk->len) ji++; else if (jc == '"') jin_s = false; continue; }
            if (jc == '"') { jin_s = true; continue; }
            if (jc == '{' || jc == '[') { if (++jdepth > 128) return VAL_NIL; }
            else if (jc == '}' || jc == ']') { if (jdepth > 0) jdepth--; }
        }
    }
    if (argc < 1) return VAL_NIL;
    vm.gc_lock++;
    const char *p = val_to_str(argv[0])->chars;
    Val r = jval(&p);
    vm.gc_lock--;
    return r;
}

static char *read_all_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return NULL; }
    char *b = (char *)malloc((size_t)sz + 1);
    size_t rd = fread(b, 1, (size_t)sz, f);
    b[rd] = '\0';
    fclose(f);
    if (out_len) *out_len = rd;
    return b;
}
static Val bi_read_file(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr(""));
    size_t n = 0;
    char *b = read_all_file(val_to_str(argv[0])->chars, &n);
    if (!b) return OBJ_VAL(cstr(""));
    ObjStr *r = new_str(b, n);
    free(b);
    return OBJ_VAL(r);
}
static Val bi_write_file(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    FILE *f = fopen(val_to_str(argv[0])->chars, "wb");
    if (!f) return VAL_FALSE;
    ObjStr *d = val_to_str(argv[1]);
    fwrite(d->chars, 1, d->len, f);
    fclose(f);
    return VAL_TRUE;
}
static Val bi_db_new(int argc, Val *argv) { (void)argc; (void)argv; return OBJ_VAL(new_list(16)); }
static Val bi_db_insert(int argc, Val *argv) {
    if (argc >= 2 && IS_KIND(argv[0], OBJ_LIST)) { list_push(AS_LIST(argv[0]), argv[1]); return num_val((double)AS_LIST(argv[0])->len); }
    return num_val(0);
}
static Val bi_db_where(int argc, Val *argv) {
    vm.gc_lock++;
    ObjList *out = new_list(8);
    if (argc >= 3 && IS_KIND(argv[0], OBJ_LIST)) {
        ObjList *t = AS_LIST(argv[0]);
        ObjStr *k = val_to_str(argv[1]);
        Val want = argv[2];
        for (size_t i = 0; i < t->len; i++) {
            Val row = t->items[i], fv = VAL_NIL;
            if (IS_KIND(row, OBJ_MAP) && map_get(AS_MAP(row), k, &fv) && val_eq(fv, want)) list_push(out, row);
        }
    }
    vm.gc_lock--;
    return OBJ_VAL(out);
}
static Val bi_db_save(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    Val js = bi_json_stringify(1, &argv[0]);
    Val args[2] = { argv[1], js };
    return bi_write_file(2, args);
}
static Val bi_db_load(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(new_list(8));
    size_t n = 0;
    char *b = read_all_file(val_to_str(argv[0])->chars, &n);
    if (!b) return OBJ_VAL(new_list(8));
    vm.gc_lock++;
    const char *p = b;
    Val r = jval(&p);
    free(b);
    vm.gc_lock--;
    return IS_KIND(r, OBJ_LIST) ? r : OBJ_VAL(new_list(8));
}

static uint32_t ror32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }
static Val bi_sha256(int argc, Val *argv) {
    static const uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    ObjStr *in = argc ? val_to_str(argv[0]) : cstr("");
    size_t mlen = in->len, plen = ((mlen + 9 + 63) / 64) * 64;
    uint8_t *buf = (uint8_t *)calloc(1, plen);
    memcpy(buf, in->chars, mlen);
    buf[mlen] = 0x80;
    uint64_t bits = (uint64_t)mlen * 8;
    for (int i = 0; i < 8; i++) buf[plen - 1 - i] = (uint8_t)((bits >> (i * 8)) & 0xFF);
    uint32_t H[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    for (size_t off = 0; off < plen; off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = ((uint32_t)buf[off+i*4]<<24)|((uint32_t)buf[off+i*4+1]<<16)|((uint32_t)buf[off+i*4+2]<<8)|buf[off+i*4+3];
        for (int i = 16; i < 64; i++) w[i] = w[i-16] + (ror32(w[i-15],7)^ror32(w[i-15],18)^(w[i-15]>>3)) + w[i-7] + (ror32(w[i-2],17)^ror32(w[i-2],19)^(w[i-2]>>10));
        uint32_t a=H[0],b=H[1],c=H[2],d=H[3],e=H[4],f=H[5],g=H[6],h=H[7];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = h + (ror32(e,6)^ror32(e,11)^ror32(e,25)) + ((e&f)^(~e&g)) + K[i] + w[i];
            uint32_t t2 = (ror32(a,2)^ror32(a,13)^ror32(a,22)) + ((a&b)^(a&c)^(b&c));
            h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        H[0]+=a; H[1]+=b; H[2]+=c; H[3]+=d; H[4]+=e; H[5]+=f; H[6]+=g; H[7]+=h;
    }
    free(buf);
    char hex[65];
    for (int i = 0; i < 8; i++) snprintf(hex + i * 8, 9, "%08x", H[i]);
    return OBJ_VAL(new_str(hex, 64));
}
static Val bi_b64_enc(int argc, Val *argv) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    ObjStr *s = argc ? val_to_str(argv[0]) : cstr("");
    SB sb; sb_init(&sb, ((s->len + 2) / 3) * 4 + 4);
    for (size_t i = 0; i < s->len; i += 3) {
        uint32_t b0 = (uint8_t)s->chars[i], b1 = i+1 < s->len ? (uint8_t)s->chars[i+1] : 0, b2 = i+2 < s->len ? (uint8_t)s->chars[i+2] : 0;
        uint32_t t = (b0 << 16) | (b1 << 8) | b2;
        char q[4] = { T[(t>>18)&63], T[(t>>12)&63], i+1<s->len ? T[(t>>6)&63] : '=', i+2<s->len ? T[t&63] : '=' };
        sb_add(&sb, q, 4);
    }
    ObjStr *r = new_str(sb.buf, sb.len);
    free(sb.buf);
    return OBJ_VAL(r);
}
static int b64v(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}
static Val bi_b64_dec(int argc, Val *argv) {
    ObjStr *s = argc ? val_to_str(argv[0]) : cstr("");
    SB sb; sb_init(&sb, s->len);
    for (size_t i = 0; i + 3 < s->len; i += 4) {
        int v0=b64v(s->chars[i]), v1=b64v(s->chars[i+1]), v2=s->chars[i+2]=='='?0:b64v(s->chars[i+2]), v3=s->chars[i+3]=='='?0:b64v(s->chars[i+3]);
        if (v0<0||v1<0||v2<0||v3<0) break;
        uint32_t t = ((uint32_t)v0<<18)|((uint32_t)v1<<12)|((uint32_t)v2<<6)|(uint32_t)v3;
        char c0=(char)((t>>16)&255), c1=(char)((t>>8)&255), c2=(char)(t&255);
        sb_add(&sb, &c0, 1);
        if (s->chars[i+2] != '=') sb_add(&sb, &c1, 1);
        if (s->chars[i+3] != '=') sb_add(&sb, &c2, 1);
    }
    ObjStr *r = new_str(sb.buf, sb.len);
    free(sb.buf);
    return OBJ_VAL(r);
}

static Val bi_gui_alert(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
#ifdef _WIN32
    MessageBoxA(NULL, val_to_str(argv[1])->chars, val_to_str(argv[0])->chars, MB_OK | MB_ICONINFORMATION);
#else
    printf("[GUI %s] %s\n", val_to_str(argv[0])->chars, val_to_str(argv[1])->chars);
#endif
    return VAL_TRUE;
}
static Val bi_web_save(int argc, Val *argv) {
    if (argc < 3) return VAL_FALSE;
    ObjStr *path = val_to_str(argv[0]), *title = val_to_str(argv[1]), *body = val_to_str(argv[2]);
    SB sb; sb_init(&sb, body->len + 512);
    sb_cstr(&sb, "<!DOCTYPE html><html><head><meta charset='utf-8'><title>");
    sb_add(&sb, title->chars, title->len);
    sb_cstr(&sb, "</title><style>body{margin:0;font-family:Segoe UI,sans-serif;background:#0d1117;color:#e6edf3;padding:24px;}h1{color:#38bdf8;margin-top:0;}.card{background:#161b22;border:1px solid #30363d;border-radius:10px;padding:16px;margin:12px 0;}button{background:#38bdf8;color:#050b14;border:none;padding:9px 16px;border-radius:7px;font-weight:700;cursor:pointer;}</style></head><body>");
    sb_add(&sb, body->chars, body->len);
    sb_cstr(&sb, "</body></html>");
    FILE *f = fopen(path->chars, "wb");
    if (!f) { free(sb.buf); return VAL_FALSE; }
    fwrite(sb.buf, 1, sb.len, f);
    fclose(f);
    free(sb.buf);
    printf("PREVIEW:%s\n", path->chars);
    fflush(stdout);
    return VAL_TRUE;
}
static Val bi_build_target(int argc, Val *argv) {
    if (argc < 3) return VAL_FALSE;
    char cmd[1024];
    ObjStr *src = val_to_str(argv[0]), *tgt = val_to_str(argv[1]), *out = val_to_str(argv[2]);
    if (strcmp(tgt->chars, "freestanding") == 0) snprintf(cmd, sizeof(cmd), "nexusc build %s --freestanding -o %s", src->chars, out->chars);
    else snprintf(cmd, sizeof(cmd), "nexusc build %s --target %s -o %s", src->chars, tgt->chars, out->chars);
    return BOOL_VAL(system(cmd) == 0);
}

static void gfx_plot(int x, int y, float z, uint32_t col) {
    if (x < 0 || y < 0 || x >= vm.gw || y >= vm.gh) return;
    int idx = y * vm.gw + x;
    if (z < vm.gzb[idx]) { vm.gzb[idx] = z; vm.gfb[idx] = col; }
}
static Val bi_gfx_init(int argc, Val *argv) {
    free(vm.gfb); free(vm.gzb);
    vm.gw = argc >= 1 ? (int)as_num(argv[0]) : 320;
    if (vm.gw < 4) vm.gw = 320;
    vm.gh = argc >= 2 ? (int)as_num(argv[1]) : 240;
    if (vm.gh < 4) vm.gh = 240;
    vm.gfb = (uint32_t *)calloc((size_t)(vm.gw * vm.gh), sizeof(uint32_t));
    vm.gzb = (float *)malloc((size_t)(vm.gw * vm.gh) * sizeof(float));
    for (int i = 0; i < vm.gw * vm.gh; i++) vm.gzb[i] = 1e9f;
    return VAL_TRUE;
}
static Val bi_gfx_clear(int argc, Val *argv) {
    if (!vm.gfb) return VAL_NIL;
    uint32_t r = argc>=1?(uint32_t)as_num(argv[0]):0, g = argc>=2?(uint32_t)as_num(argv[1]):0, b = argc>=3?(uint32_t)as_num(argv[2]):0;
    uint32_t col = ((r&255)<<16)|((g&255)<<8)|(b&255);
    for (int i = 0; i < vm.gw * vm.gh; i++) { vm.gfb[i] = col; vm.gzb[i] = 1e9f; }
    return VAL_NIL;
}
static Val bi_gfx_rect(int argc, Val *argv) {
    if (!vm.gfb || argc < 7) return VAL_NIL;
    int x0=(int)as_num(argv[0]), y0=(int)as_num(argv[1]), rw=(int)as_num(argv[2]), rh=(int)as_num(argv[3]);
    uint32_t col = (((uint32_t)as_num(argv[4])&255)<<16)|(((uint32_t)as_num(argv[5])&255)<<8)|((uint32_t)as_num(argv[6])&255);
    for (int dy = 0; dy < rh; dy++) for (int dx = 0; dx < rw; dx++) gfx_plot(x0+dx, y0+dy, 0.2f, col);
    return VAL_NIL;
}
static Val bi_gfx_cube(int argc, Val *argv) {
    if (!vm.gfb || argc < 3) return VAL_NIL;
    double ay = as_num(argv[0]), ax = as_num(argv[1]), cz = as_num(argv[2]);
    static const double V[8][3] = {{-1,-1,-1},{1,-1,-1},{1,1,-1},{-1,1,-1},{-1,-1,1},{1,-1,1},{1,1,1},{-1,1,1}};
    static const int T[12][3] = {{0,1,2},{0,2,3},{5,4,7},{5,7,6},{4,0,3},{4,3,7},{1,5,6},{1,6,2},{3,2,6},{3,6,7},{4,5,1},{4,1,0}};
    static const uint32_t C[6] = {0x38bdf8, 0x818cf8, 0x22c55e, 0xfacc15, 0xf472b6, 0xfb923c};
    double sx[8], sy[8], sz[8];
    double cy=cos(ay), sy0=sin(ay), cx=cos(ax), sx0=sin(ax);
    double fl = (double)(vm.gw < vm.gh ? vm.gw : vm.gh) * 0.9;
    for (int i = 0; i < 8; i++) {
        double x = V[i][0]*cy + V[i][2]*sy0, z = -V[i][0]*sy0 + V[i][2]*cy;
        double y = V[i][1]*cx - z*sx0, z2 = V[i][1]*sx0 + z*cx + cz;
        sx[i] = vm.gw*0.5 + (x*fl)/z2; sy[i] = vm.gh*0.5 - (y*fl)/z2; sz[i] = z2;
    }
    for (int ti = 0; ti < 12; ti++) {
        int a=T[ti][0], b=T[ti][1], c=T[ti][2];
        double minx=fmin(sx[a],fmin(sx[b],sx[c])), maxx=fmax(sx[a],fmax(sx[b],sx[c]));
        double miny=fmin(sy[a],fmin(sy[b],sy[c])), maxy=fmax(sy[a],fmax(sy[b],sy[c]));
        double area = (sx[b]-sx[a])*(sy[c]-sy[a]) - (sy[b]-sy[a])*(sx[c]-sx[a]);
        if (fabs(area) < 1e-4) continue;
        for (int y = (int)miny; y <= (int)maxy; y++) for (int x = (int)minx; x <= (int)maxx; x++) {
            double w0 = ((sx[b]-x)*(sy[c]-y)-(sy[b]-y)*(sx[c]-x))/area;
            double w1 = ((sx[c]-x)*(sy[a]-y)-(sy[c]-y)*(sx[a]-x))/area;
            double w2 = 1.0 - w0 - w1;
            if (w0>=0 && w1>=0 && w2>=0) gfx_plot(x, y, (float)(w0*sz[a]+w1*sz[b]+w2*sz[c]), C[ti/2]);
        }
    }
    return VAL_NIL;
}
static Val bi_gfx_save(int argc, Val *argv) {
    if (!vm.gfb || argc < 1) return VAL_FALSE;
    ObjStr *p = val_to_str(argv[0]);
    FILE *f = fopen(p->chars, "wb");
    if (!f) return VAL_FALSE;
    int row_pad = (4 - (vm.gw * 3) % 4) % 4, img_sz = (vm.gw * 3 + row_pad) * vm.gh, fsz = 54 + img_sz;
    uint8_t hdr[54] = {0};
    hdr[0]='B'; hdr[1]='M';
    memcpy(hdr+2, &fsz, 4); hdr[10]=54; hdr[14]=40;
    memcpy(hdr+18, &vm.gw, 4); memcpy(hdr+22, &vm.gh, 4); hdr[26]=1; hdr[28]=24; memcpy(hdr+34, &img_sz, 4);
    fwrite(hdr, 1, 54, f);
    uint8_t pad[3] = {0};
    for (int y = vm.gh - 1; y >= 0; y--) {
        for (int x = 0; x < vm.gw; x++) {
            uint32_t c = vm.gfb[y*vm.gw+x];
            uint8_t bgr[3] = {(uint8_t)(c&255),(uint8_t)((c>>8)&255),(uint8_t)((c>>16)&255)};
            fwrite(bgr, 1, 3, f);
        }
        if (row_pad) fwrite(pad, 1, (size_t)row_pad, f);
    }
    fclose(f);
    printf("PREVIEW:%s\n", p->chars);
    fflush(stdout);
    return VAL_TRUE;
}

static double dsig(double x) { if (x > 20) x = 20; if (x < -20) x = -20; return 1.0 / (1.0 + exp(-x)); }
static Val bi_ai_train_mlp(int argc, Val *argv) {
    if (argc < 5 || !IS_KIND(argv[0], OBJ_LIST) || !IS_KIND(argv[1], OBJ_LIST)) return VAL_NIL;
    ObjList *xl = AS_LIST(argv[0]), *yl = AS_LIST(argv[1]);
    size_t ns = xl->len;
    if (!ns || yl->len != ns) return VAL_NIL;
    size_t in_d = AS_LIST(xl->items[0])->len, out_d = AS_LIST(yl->items[0])->len;
    size_t hid = (size_t)as_num(argv[2]), epochs = (size_t)as_num(argv[3]);
    double lr = as_num(argv[4]);
    double *xb = (double *)malloc(ns*in_d*8), *yb = (double *)malloc(ns*out_d*8);
    double *w1 = (double *)malloc(in_d*hid*8), *b1 = (double *)calloc(hid, 8);
    double *w2 = (double *)malloc(hid*out_d*8), *b2 = (double *)calloc(out_d, 8);
    double *ha = (double *)malloc(hid*8), *dh = (double *)malloc(hid*8), *do_ = (double *)malloc(out_d*8);
    for (size_t s = 0; s < ns; s++) {
        for (size_t i = 0; i < in_d; i++) xb[s*in_d+i] = as_num(AS_LIST(xl->items[s])->items[i]);
        for (size_t o = 0; o < out_d; o++) yb[s*out_d+o] = as_num(AS_LIST(yl->items[s])->items[o]);
    }
    uint64_t seed = 1337;
    for (size_t k = 0; k < in_d*hid; k++) { seed = seed*6364136223846793005ULL + 1442695040888963407ULL; w1[k] = (double)((seed>>33)%2000)/1000.0 - 1.0; }
    for (size_t k = 0; k < hid; k++) b1[k] = 0.1*((double)k - 1.5);
    for (size_t k = 0; k < hid*out_d; k++) { seed = seed*6364136223846793005ULL + 1442695040888963407ULL; w2[k] = (double)((seed>>33)%2000)/1000.0 - 1.0; }
    double loss = 0.0;
    for (size_t ep = 0; ep < epochs; ep++) {
        double terr = 0.0;
        for (size_t s = 0; s < ns; s++) {
            for (size_t j = 0; j < hid; j++) { double sum = b1[j]; for (size_t i = 0; i < in_d; i++) sum += xb[s*in_d+i]*w1[i*hid+j]; ha[j] = dsig(sum); }
            for (size_t o = 0; o < out_d; o++) {
                double sum = b2[o]; for (size_t j = 0; j < hid; j++) sum += ha[j]*w2[j*out_d+o];
                double yp = dsig(sum), df = yp - yb[s*out_d+o]; terr += df*df; do_[o] = df*yp*(1.0-yp);
            }
            for (size_t j = 0; j < hid; j++) {
                double acc = 0.0; for (size_t o = 0; o < out_d; o++) acc += do_[o]*w2[j*out_d+o];
                dh[j] = acc*ha[j]*(1.0-ha[j]);
            }
            for (size_t j = 0; j < hid; j++) {
                for (size_t o = 0; o < out_d; o++) w2[j*out_d+o] -= lr*ha[j]*do_[o];
                for (size_t i = 0; i < in_d; i++) w1[i*hid+j] -= lr*xb[s*in_d+i]*dh[j];
                b1[j] -= lr*dh[j];
            }
            for (size_t o = 0; o < out_d; o++) b2[o] -= lr*do_[o];
        }
        loss = terr / (double)(ns * out_d);
    }
    vm.gc_lock++;
    ObjMap *m = new_map();
    map_set(m, cstr("in_dim"), num_val((double)in_d)); map_set(m, cstr("hid"), num_val((double)hid));
    map_set(m, cstr("out_dim"), num_val((double)out_d)); map_set(m, cstr("loss"), num_val(loss));
    ObjList *lw1 = new_list(in_d*hid), *lb1 = new_list(hid), *lw2 = new_list(hid*out_d), *lb2 = new_list(out_d);
    for (size_t k = 0; k < in_d*hid; k++) list_push(lw1, num_val(w1[k]));
    for (size_t k = 0; k < hid; k++) list_push(lb1, num_val(b1[k]));
    for (size_t k = 0; k < hid*out_d; k++) list_push(lw2, num_val(w2[k]));
    for (size_t k = 0; k < out_d; k++) list_push(lb2, num_val(b2[k]));
    map_set(m, cstr("w1"), OBJ_VAL(lw1)); map_set(m, cstr("b1"), OBJ_VAL(lb1));
    map_set(m, cstr("w2"), OBJ_VAL(lw2)); map_set(m, cstr("b2"), OBJ_VAL(lb2));
    vm.gc_lock--;
    free(xb); free(yb); free(w1); free(b1); free(w2); free(b2); free(ha); free(dh); free(do_);
    return OBJ_VAL(m);
}
static Val bi_ai_predict_mlp(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_MAP) || !IS_KIND(argv[1], OBJ_LIST)) return VAL_NIL;
    ObjMap *m = AS_MAP(argv[0]);
    ObjList *xr = AS_LIST(argv[1]);
    Val vin=0,vh=0,vo=0,vw1=0,vb1=0,vw2=0,vb2=0;
    map_get(m, cstr("in_dim"), &vin); map_get(m, cstr("hid"), &vh); map_get(m, cstr("out_dim"), &vo);
    map_get(m, cstr("w1"), &vw1); map_get(m, cstr("b1"), &vb1); map_get(m, cstr("w2"), &vw2); map_get(m, cstr("b2"), &vb2);
    size_t in_d=(size_t)as_num(vin), hid=(size_t)as_num(vh), out_d=(size_t)as_num(vo);
    ObjList *lw1=AS_LIST(vw1), *lb1=AS_LIST(vb1), *lw2=AS_LIST(vw2), *lb2=AS_LIST(vb2);
    double *ha = (double *)malloc(hid * 8);
    for (size_t j = 0; j < hid; j++) {
        double sum = as_num(lb1->items[j]);
        for (size_t i = 0; i < in_d; i++) sum += as_num(xr->items[i]) * as_num(lw1->items[i*hid+j]);
        ha[j] = dsig(sum);
    }
    vm.gc_lock++;
    ObjList *out = new_list(out_d);
    for (size_t o = 0; o < out_d; o++) {
        double sum = as_num(lb2->items[o]);
        for (size_t j = 0; j < hid; j++) sum += ha[j] * as_num(lw2->items[j*out_d+o]);
        list_push(out, num_val(dsig(sum)));
    }
    vm.gc_lock--;
    free(ha);
    return OBJ_VAL(out);
}

/* Multi-Threaded Concurrent HTTP/1.1 Server + Native HTTP Client (WinSock2 + POSIX) */
static void nx_net_init(void) {
#ifdef _WIN32
    static bool inited = false;
    if (!inited) { WSADATA wsa; WSAStartup(MAKEWORD(2, 2), &wsa); inited = true; }
#endif
}
typedef struct { nx_sock_t cli; Val handler; } HttpWorkerArg;

#ifdef _WIN32
static DWORD WINAPI http_worker_proc(LPVOID arg)
#else
static void *http_worker_proc(void *arg)
#endif
{
    HttpWorkerArg *wa = (HttpWorkerArg *)arg;
    nx_sock_t cli = wa->cli;
    Val handler = wa->handler;
    free(wa);

    char *rbuf = (char *)malloc(65536);
    int total = 0, hdr_len = -1, content_len = 0;
    while (total < 65530) {
        int got = (int)recv(cli, rbuf + total, 65530 - total, 0);
        if (got <= 0) break;
        total += got;
        rbuf[total] = '\0';
        if (hdr_len < 0) {
            char *he = strstr(rbuf, "\r\n\r\n");
            if (he) {
                hdr_len = (int)(he - rbuf) + 4;
                char *cl = strstr(rbuf, "Content-Length:");
                if (!cl) cl = strstr(rbuf, "content-length:");
                if (cl && cl < he) content_len = atoi(cl + 15);
            }
        }
        if (hdr_len >= 0 && total >= hdr_len + content_len) break;
    }

    if (total > 0) {
        char *sp1 = strchr(rbuf, ' ');
        char *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
        const char *body_ptr = (hdr_len >= 0 && hdr_len <= total) ? (rbuf + hdr_len) : "";
        size_t body_len = (hdr_len >= 0 && hdr_len <= total) ? (size_t)(total - hdr_len) : 0;

        SB sb; sb_init(&sb, 512);
        nx_lock(&g_vm_lock);
        vm.gc_lock++;
        ObjMap *req = new_map();
        map_set(req, cstr("method"), OBJ_VAL(sp1 ? new_str(rbuf, (size_t)(sp1 - rbuf)) : cstr("GET")));
        map_set(req, cstr("path"),   OBJ_VAL((sp1 && sp2) ? new_str(sp1 + 1, (size_t)(sp2 - sp1 - 1)) : cstr("/")));
        map_set(req, cstr("body"),   OBJ_VAL(new_str(body_ptr, body_len)));
        vm.gc_lock--;

        Val rarg = OBJ_VAL(req), resp = VAL_NIL;
        vm_call_sync(handler, 1, &rarg, &resp);

        int status = 200;
        ObjStr *ctype = cstr("text/plain; charset=utf-8"), *rbody = cstr("");
        if (IS_KIND(resp, OBJ_MAP)) {
            Val sv = 0, cv = 0, bv = 0;
            if (map_get(AS_MAP(resp), cstr("status"), &sv) && IS_NUM(sv)) status = (int)as_num(sv);
            if (map_get(AS_MAP(resp), cstr("content_type"), &cv)) ctype = val_to_str(cv);
            if (map_get(AS_MAP(resp), cstr("body"), &bv)) rbody = val_to_str(bv);
        } else {
            rbody = val_to_str(resp);
        }
        char hbuf[256];
        snprintf(hbuf, sizeof(hbuf), "HTTP/1.1 %d OK\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                 status, ctype->chars, rbody->len);
        sb_cstr(&sb, hbuf);
        sb_add(&sb, rbody->chars, rbody->len);
        nx_unlock(&g_vm_lock);

        size_t sent = 0;
        while (sent < sb.len) {
            int n = (int)send(cli, sb.buf + sent, (int)(sb.len - sent), 0);
            if (n <= 0) break;
            sent += (size_t)n;
        }
        free(sb.buf);
    }
    free(rbuf);
    nx_close_sock(cli);
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static Val bi_http_serve(int argc, Val *argv) {
    if (argc < 3) return num_val(-1);
    int port = (int)as_num(argv[0]), max_reqs = (int)as_num(argv[1]);
    Val handler = argv[2];
    if (IS_KIND(handler, OBJ_STR)) {
        Val fn = VAL_NIL;
        if (!map_get(vm.globals, AS_STR(handler), &fn)) return num_val(-4);
        handler = fn;
    }
    nx_net_init();
    nx_sock_t srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == NX_BAD_SOCK) return num_val(-1);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port); sa.sin_addr.s_addr = INADDR_ANY;
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(srv, 64) != 0) { nx_close_sock(srv); return num_val(-2); }

    Val *hroot = vm.sp;
    *vm.sp++ = handler;
    int served = 0;
#ifdef _WIN32
    HANDLE ths[64]; int tcnt = 0;
#else
    pthread_t ths[64]; int tcnt = 0;
#endif
    nx_unlock(&g_vm_lock);
    while (max_reqs <= 0 || served < max_reqs) {
        nx_sock_t cli = accept(srv, NULL, NULL);
        if (cli == NX_BAD_SOCK) break;
        HttpWorkerArg *wa = (HttpWorkerArg *)malloc(sizeof(HttpWorkerArg));
        wa->cli = cli; wa->handler = handler;
#ifdef _WIN32
        HANDLE h = CreateThread(NULL, 0, http_worker_proc, wa, 0, NULL);
        if (h) {
            if (max_reqs > 0) {
                ths[tcnt++] = h;
                if (tcnt == 64) { WaitForMultipleObjects(64, ths, TRUE, INFINITE); for (int k = 0; k < 64; k++) CloseHandle(ths[k]); tcnt = 0; }
            } else CloseHandle(h);
        } else { http_worker_proc(wa); }
#else
        pthread_t pt;
        if (pthread_create(&pt, NULL, http_worker_proc, wa) == 0) {
            if (max_reqs > 0) {
                ths[tcnt++] = pt;
                if (tcnt == 64) { for (int k = 0; k < 64; k++) pthread_join(ths[k], NULL); tcnt = 0; }
            } else pthread_detach(pt);
        } else { http_worker_proc(wa); }
#endif
        served++;
    }
#ifdef _WIN32
    if (tcnt > 0) { WaitForMultipleObjects((DWORD)tcnt, ths, TRUE, INFINITE); for (int k = 0; k < tcnt; k++) CloseHandle(ths[k]); }
#else
    for (int k = 0; k < tcnt; k++) pthread_join(ths[k], NULL);
#endif
    nx_lock(&g_vm_lock);
    vm.sp = hroot;
    nx_close_sock(srv);
    return num_val((double)served);
}

static Val bi_http_request(int argc, Val *argv) {
    if (argc < 4) return VAL_NIL;
    ObjStr *method = val_to_str(argv[0]), *host = val_to_str(argv[1]), *path = val_to_str(argv[3]);
    int port = (int)as_num(argv[2]);
    ObjStr *body = argc >= 5 ? val_to_str(argv[4]) : cstr("");
    nx_net_init();
    nx_sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == NX_BAD_SOCK) return VAL_NIL;
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port);
    unsigned long ip = inet_addr(host->chars);
    if (ip == INADDR_NONE) {
        struct hostent *he = gethostbyname(host->chars);
        if (!he) { nx_close_sock(s); return VAL_NIL; }
        memcpy(&sa.sin_addr, he->h_addr_list[0], 4);
    } else sa.sin_addr.s_addr = (uint32_t)ip;
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0) { nx_close_sock(s); return VAL_NIL; }

    SB req; sb_init(&req, body->len + 256);
    char hb[512];
    snprintf(hb, sizeof(hb), "%s %s HTTP/1.1\r\nHost: %s:%d\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
             method->chars, path->chars, host->chars, port, body->len);
    sb_cstr(&req, hb); sb_add(&req, body->chars, body->len);
    send(s, req.buf, (int)req.len, 0); free(req.buf);

    SB resp; sb_init(&resp, 1024); char tmp[4096]; int got;
    while ((got = (int)recv(s, tmp, sizeof(tmp), 0)) > 0) sb_add(&resp, tmp, (size_t)got);
    nx_close_sock(s);

    int status = 0;
    char *sp = strchr(resp.buf, ' ');
    if (sp) status = atoi(sp + 1);
    char *he = strstr(resp.buf, "\r\n\r\n");
    const char *rb = he ? (he + 4) : "";
    size_t rbl = he ? (resp.len - (size_t)(rb - resp.buf)) : 0;

    vm.gc_lock++;
    ObjMap *out = new_map();
    map_set(out, cstr("status"), num_val((double)status));
    map_set(out, cstr("body"), OBJ_VAL(new_str(rb, rbl)));
    vm.gc_lock--;
    free(resp.buf);
    return OBJ_VAL(out);
}

static Val bi_env_get(int argc, Val *argv) {
    if (argc < 1) return VAL_NIL;
    const char *v = getenv(val_to_str(argv[0])->chars);
    if (!v) return argc >= 2 ? argv[1] : VAL_NIL;
    return OBJ_VAL(cstr(v));
}
static Val bi_sleep_ms(int argc, Val *argv) {
    if (argc >= 1 && IS_NUM(argv[0])) {
        int ms = (int)as_num(argv[0]);
        nx_unlock(&g_vm_lock);
        nx_sleep_ms(ms);
        nx_lock(&g_vm_lock);
    }
    return VAL_NIL;
}

/* User-Level Concurrency: Lock-Free Multi-Core JIT `spawn`/`await` + Thread-Safe Channels */
#ifdef _WIN32
static DWORD WINAPI spawn_worker_proc(LPVOID arg)
#else
static void *spawn_worker_proc(void *arg)
#endif
{
    ObjTask *t = (ObjTask *)arg;
    if (t->jit_mode == JIT_I64) {
        JitI64Fn jfn;
        memcpy(&jfn, &t->jit_code, sizeof(jfn));
        int64_t r = jfn(t->ia[0], t->ia[1], t->ia[2], t->ia[3]);
        t->result = num_val((double)r);
        t->done = true;
    } else if (t->jit_mode == JIT_F64) {
        JitF64Fn jfn;
        memcpy(&jfn, &t->jit_code, sizeof(jfn));
        double r = jfn(t->fa[0], t->fa[1], t->fa[2], t->fa[3]);
        t->result = num_val(r);
        t->done = true;
    } else if (t->jit_mode == JIT_TENSOR) {
        JitTensorCtx ctx;
        for (int k = 0; k < 4; k++) {
            ctx.fargs[k] = t->fa[k];
            ctx.tptrs[k] = t->tptrs[k];
            ctx.tlens[k] = t->tlens[k];
        }
        JitTensorFn jfn;
        memcpy(&jfn, &t->jit_code, sizeof(jfn));
        double r = jfn(&ctx);
        t->result = num_val(r);
        t->done = true;
    } else {
        nx_lock(&g_vm_lock);
        Val res = VAL_NIL;
        vm_call_sync(t->fn_val, t->argc, t->args, &res);
        t->result = res;
        t->done = true;
        nx_unlock(&g_vm_lock);
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

static Val bi_spawn(int argc, Val *argv) {
    if (argc < 1) return VAL_NIL;
    ObjTask *t = (ObjTask *)alloc_obj(sizeof(ObjTask), OBJ_TASK);
    t->fn_val = argv[0];
    t->argc = argc - 1;
    if (t->argc > 4) t->argc = 4;
    for (int i = 0; i < t->argc; i++) t->args[i] = argv[i + 1];
    t->result = VAL_NIL;

    if (IS_KIND(t->fn_val, OBJ_CLOSURE)) {
        ObjClosure *cl = AS_CLOSURE(t->fn_val);
        if (cl->fn->jit_state == JIT_NONE && t->argc == cl->fn->arity && t->argc <= 4) {
            uint8_t tm = 0;
            for (int k = 0; k < t->argc; k++) {
                if (IS_KIND(t->args[k], OBJ_TENSOR)) tm |= (uint8_t)(1U << k);
            }
            if (tm != 0) jit_compile_tensor(cl->fn, tm);
            else jit_try_compile(cl->fn);
        } else if (cl->fn->jit_state == JIT_NONE) {
            jit_try_compile(cl->fn);
        }
        if (cl->fn->jit_state == JIT_TENSOR && t->argc == cl->fn->arity) {
            bool ok_t = true;
            for (int k = 0; k < t->argc; k++) {
                if ((cl->fn->jit_tmask >> k) & 1) {
                    if (!IS_KIND(t->args[k], OBJ_TENSOR)) { ok_t = false; break; }
                    t->tptrs[k] = AS_TENSOR(t->args[k])->data;
                    t->tlens[k] = (uint64_t)AS_TENSOR(t->args[k])->len;
                    t->fa[k] = 0.0;
                } else {
                    if (!IS_NUM(t->args[k])) { ok_t = false; break; }
                    t->fa[k] = as_num(t->args[k]);
                    t->tptrs[k] = NULL;
                    t->tlens[k] = 0;
                }
            }
            if (ok_t) { t->jit_mode = JIT_TENSOR; t->jit_code = cl->fn->jit_code; }
        } else if (cl->fn->jit_state == JIT_I64 && t->argc == cl->fn->arity) {
            bool all_i = true;
            for (int k = 0; k < t->argc; k++) {
                if (!IS_NUM(t->args[k]) || !is_exact_i64(as_num(t->args[k]))) { all_i = false; break; }
                t->ia[k] = (int64_t)as_num(t->args[k]);
            }
            if (all_i) { t->jit_mode = JIT_I64; t->jit_code = cl->fn->jit_code; }
        } else if (cl->fn->jit_state == JIT_F64 && t->argc == cl->fn->arity) {
            bool all_f = true;
            for (int k = 0; k < t->argc; k++) {
                if (!IS_NUM(t->args[k])) { all_f = false; break; }
                t->fa[k] = as_num(t->args[k]);
            }
            if (all_f) { t->jit_mode = JIT_F64; t->jit_code = cl->fn->jit_code; }
        }
    }
#ifdef _WIN32
    t->th = CreateThread(NULL, 0, spawn_worker_proc, t, 0, NULL);
#else
    if (pthread_create(&t->th, NULL, spawn_worker_proc, t) == 0) t->has_th = true;
#endif
    return OBJ_VAL(t);
}

static Val bi_await(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_TASK)) return VAL_NIL;
    ObjTask *t = AS_TASK(argv[0]);
    if (!t->joined) {
        nx_unlock(&g_vm_lock);
#ifdef _WIN32
        if (t->th) { WaitForSingleObject(t->th, INFINITE); CloseHandle(t->th); t->th = NULL; }
#else
        if (t->has_th) pthread_join(t->th, NULL);
#endif
        nx_lock(&g_vm_lock);
        t->joined = true;
    }
    return t->result;
}

static Val bi_chan_new(int argc, Val *argv) {
    size_t cap = (argc >= 1 && IS_NUM(argv[0]) && as_num(argv[0]) >= 1) ? (size_t)as_num(argv[0]) : 64;
    ObjChan *ch = (ObjChan *)alloc_obj(sizeof(ObjChan), OBJ_CHAN);
    ch->cap = cap;
    ch->buf = (Val *)calloc(cap, sizeof(Val));
    nx_mutex_init(&ch->mu);
#ifdef _WIN32
    ch->sem = CreateSemaphoreA(NULL, 0, 1000000, NULL);
#else
    pthread_cond_init(&ch->cv, NULL);
#endif
    return OBJ_VAL(ch);
}

static Val bi_chan_send(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_CHAN)) return VAL_FALSE;
    ObjChan *ch = AS_CHAN(argv[0]);
    nx_lock(&ch->mu);
    if (ch->count >= ch->cap) {
        size_t ncap = ch->cap * 2;
        Val *nb = (Val *)calloc(ncap, sizeof(Val));
        for (size_t i = 0; i < ch->count; i++) nb[i] = ch->buf[(ch->head + i) % ch->cap];
        free(ch->buf);
        ch->buf = nb;
        ch->head = 0;
        ch->tail = ch->count;
        ch->cap = ncap;
    }
    ch->buf[ch->tail] = argv[1];
    ch->tail = (ch->tail + 1) % ch->cap;
    ch->count++;
#ifdef _WIN32
    nx_unlock(&ch->mu);
    ReleaseSemaphore(ch->sem, 1, NULL);
#else
    pthread_cond_signal(&ch->cv);
    nx_unlock(&ch->mu);
#endif
    return VAL_TRUE;
}

static Val bi_chan_recv(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_CHAN)) return VAL_NIL;
    ObjChan *ch = AS_CHAN(argv[0]);
    nx_unlock(&g_vm_lock);
#ifdef _WIN32
    WaitForSingleObject(ch->sem, INFINITE);
    nx_lock(&ch->mu);
#else
    nx_lock(&ch->mu);
    while (ch->count == 0) pthread_cond_wait(&ch->cv, &ch->mu);
#endif
    Val v = VAL_NIL;
    if (ch->count > 0) {
        v = ch->buf[ch->head];
        ch->head = (ch->head + 1) % ch->cap;
        ch->count--;
    }
    nx_unlock(&ch->mu);
    nx_lock(&g_vm_lock);
    return v;
}

static Val bi_ffi_load(int argc, Val *argv) {
    if (argc < 1) return VAL_NIL;
#ifdef _WIN32
    void *h = (void *)LoadLibraryA(val_to_str(argv[0])->chars);
#else
    void *h = dlopen(val_to_str(argv[0])->chars, RTLD_LAZY);
#endif
    if (!h) return VAL_NIL;
    ObjHandle *oh = (ObjHandle *)alloc_obj(sizeof(ObjHandle), OBJ_HANDLE);
    oh->ptr = h;
    return OBJ_VAL(oh);
}
static Val bi_ffi_call(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_HANDLE)) return VAL_NIL;
#ifdef _WIN32
    FARPROC sym = GetProcAddress((HMODULE)AS_HANDLE(argv[0])->ptr, val_to_str(argv[1])->chars);
#else
    void *sym = dlsym(AS_HANDLE(argv[0])->ptr, val_to_str(argv[1])->chars);
#endif
    if (!sym) return VAL_NIL;
    intptr_t a[6] = {0};
    for (int i = 2; i < argc && i < 8; i++) {
        Val v = argv[i];
        if (IS_NUM(v)) a[i-2] = (intptr_t)(int64_t)as_num(v);
        else if (IS_BOOL(v)) a[i-2] = AS_BOOL(v) ? 1 : 0;
        else if (IS_KIND(v, OBJ_STR)) a[i-2] = (intptr_t)AS_STR(v)->chars;
        else if (IS_KIND(v, OBJ_HANDLE)) a[i-2] = (intptr_t)AS_HANDLE(v)->ptr;
    }
    typedef intptr_t (*FfiFn)(intptr_t, intptr_t, intptr_t, intptr_t, intptr_t, intptr_t);
    FfiFn fn;
    memcpy(&fn, &sym, sizeof(fn));
    return num_val((double)fn(a[0], a[1], a[2], a[3], a[4], a[5]));
}

/* Native Packed Float64 Tensor Compute Engine (Auto-Vectorized -O3) */
static Val bi_tensor_new(int argc, Val *argv) {
    size_t n = (argc >= 1 && IS_NUM(argv[0]) && as_num(argv[0]) > 0) ? (size_t)as_num(argv[0]) : 0;
    double fill = (argc >= 2 && IS_NUM(argv[1])) ? as_num(argv[1]) : 0.0;
    return OBJ_VAL(new_tensor(n, fill));
}
static Val bi_tensor_from(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_LIST)) return OBJ_VAL(new_tensor(0, 0.0));
    ObjList *l = AS_LIST(argv[0]);
    ObjTensor *t = new_tensor(l->len, 0.0);
    for (size_t i = 0; i < l->len; i++) t->data[i] = IS_NUM(l->items[i]) ? as_num(l->items[i]) : 0.0;
    return OBJ_VAL(t);
}
static Val bi_tensor_sum(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_TENSOR)) return num_val(0.0);
    ObjTensor *t = AS_TENSOR(argv[0]); double s = 0.0;
    for (size_t i = 0; i < t->len; i++) s += t->data[i];
    return num_val(s);
}
static Val bi_tensor_dot(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_TENSOR) || !IS_KIND(argv[1], OBJ_TENSOR)) return num_val(0);
    ObjTensor *a = AS_TENSOR(argv[0]), *b = AS_TENSOR(argv[1]);
    size_t n = a->len < b->len ? a->len : b->len;
#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__))
    if (nx_has_avx2_fma()) return num_val(tensor_dot_avx2(a->data, b->data, n));
#endif
    double s = 0.0;
    for (size_t i = 0; i < n; i++) s += a->data[i] * b->data[i];
    return num_val(s);
}
static Val bi_tensor_add(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_TENSOR) || !IS_KIND(argv[1], OBJ_TENSOR)) return VAL_NIL;
    ObjTensor *a = AS_TENSOR(argv[0]), *b = AS_TENSOR(argv[1]);
    size_t n = a->len < b->len ? a->len : b->len;
    ObjTensor *o = new_tensor(n, 0.0);
    for (size_t i = 0; i < n; i++) o->data[i] = a->data[i] + b->data[i];
    return OBJ_VAL(o);
}
static Val bi_tensor_mul(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_TENSOR) || !IS_KIND(argv[1], OBJ_TENSOR)) return VAL_NIL;
    ObjTensor *a = AS_TENSOR(argv[0]), *b = AS_TENSOR(argv[1]);
    size_t n = a->len < b->len ? a->len : b->len;
    ObjTensor *o = new_tensor(n, 0.0);
    for (size_t i = 0; i < n; i++) o->data[i] = a->data[i] * b->data[i];
    return OBJ_VAL(o);
}
static Val bi_tensor_scale(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_TENSOR)) return VAL_NIL;
    ObjTensor *a = AS_TENSOR(argv[0]); double s = as_num(argv[1]);
    ObjTensor *o = new_tensor(a->len, 0.0);
    for (size_t i = 0; i < a->len; i++) o->data[i] = a->data[i] * s;
    return OBJ_VAL(o);
}
static Val bi_tensor_relu(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_TENSOR)) return VAL_NIL;
    ObjTensor *a = AS_TENSOR(argv[0]); ObjTensor *o = new_tensor(a->len, 0.0);
    for (size_t i = 0; i < a->len; i++) o->data[i] = a->data[i] > 0.0 ? a->data[i] : 0.0;
    return OBJ_VAL(o);
}
typedef struct {
    const double *a;
    const double *b;
    double *c;
    size_t m0, m1, k, n;
} MatMulTask;

#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__))
__attribute__((target("avx2,fma")))
static void matmul_slice_avx2(const MatMulTask *t) {
    const double *restrict ad = t->a;
    const double *restrict bd = t->b;
    double *restrict cd = t->c;
    size_t k = t->k, n = t->n;
    const size_t BS = 64;
    for (size_t i = t->m0; i < t->m1; i++) {
        double *restrict ci = cd + i * n;
        for (size_t jj0 = 0; jj0 < n; jj0 += BS) {
            size_t jmax = (jj0 + BS < n) ? (jj0 + BS) : n;
            for (size_t kk0 = 0; kk0 < k; kk0 += BS) {
                size_t kmax = (kk0 + BS < k) ? (kk0 + BS) : k;
                for (size_t kk = kk0; kk < kmax; kk++) {
                    __m256d va = _mm256_set1_pd(ad[i * k + kk]);
                    const double *restrict bk = bd + kk * n;
                    size_t j = jj0;
                    for (; j + 4 <= jmax; j += 4) {
                        __m256d vc = _mm256_loadu_pd(ci + j);
                        __m256d vb = _mm256_loadu_pd(bk + j);
                        _mm256_storeu_pd(ci + j, _mm256_fmadd_pd(va, vb, vc));
                    }
                    double aik = ad[i * k + kk];
                    for (; j < jmax; j++) ci[j] += aik * bk[j];
                }
            }
        }
    }
}

__attribute__((target("avx2,fma")))
static double tensor_dot_avx2(const double *a, const double *b, size_t n) {
    __m256d acc = _mm256_setzero_pd();
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        acc = _mm256_fmadd_pd(_mm256_loadu_pd(a + i), _mm256_loadu_pd(b + i), acc);
    }
    double tmp[4];
    _mm256_storeu_pd(tmp, acc);
    double s = tmp[0] + tmp[1] + tmp[2] + tmp[3];
    for (; i < n; i++) s += a[i] * b[i];
    return s;
}
#endif

static void matmul_slice(const MatMulTask *t) {
#if (defined(__x86_64__) || defined(_M_X64)) && (defined(__GNUC__) || defined(__clang__))
    if (nx_has_avx2_fma()) { matmul_slice_avx2(t); return; }
#endif
    const double *restrict ad = t->a;
    const double *restrict bd = t->b;
    double *restrict cd = t->c;
    size_t k = t->k, n = t->n;
    const size_t BS = 64;
    for (size_t i = t->m0; i < t->m1; i++) {
        double *restrict ci = cd + i * n;
        for (size_t jj0 = 0; jj0 < n; jj0 += BS) {
            size_t jmax = (jj0 + BS < n) ? (jj0 + BS) : n;
            for (size_t kk0 = 0; kk0 < k; kk0 += BS) {
                size_t kmax = (kk0 + BS < k) ? (kk0 + BS) : k;
                for (size_t kk = kk0; kk < kmax; kk++) {
                    double aik = ad[i * k + kk];
                    const double *restrict bk = bd + kk * n;
                    for (size_t j = jj0; j < jmax; j++) ci[j] += aik * bk[j];
                }
            }
        }
    }
}

static Val bi_cpu_has_avx2(int argc, Val *argv) {
    (void)argc; (void)argv;
    return BOOL_VAL(nx_has_avx2_fma() != 0);
}
static Val bi_ic_stats(int argc, Val *argv) {
    (void)argc; (void)argv;
    double tot = (double)(g_ic_hits + g_ic_misses);
    double pct = tot > 0.0 ? (100.0 * (double)g_ic_hits / tot) : 0.0;
    printf("[IC] hits=%llu misses=%llu hit_rate=%.2f%%\n",
           (unsigned long long)g_ic_hits, (unsigned long long)g_ic_misses, pct);
    fflush(stdout);
    return num_val(pct);
}
static Val bi_gc_pause_ms(int argc, Val *argv) {
    (void)argc; (void)argv;
    return num_val(g_gc_last_pause_ms);
}

#ifdef _WIN32
static DWORD WINAPI matmul_worker(LPVOID arg) { matmul_slice((const MatMulTask *)arg); return 0; }
#else
static void *matmul_worker(void *arg) { matmul_slice((const MatMulTask *)arg); return NULL; }
#endif

static Val bi_tensor_matmul(int argc, Val *argv) {
    if (argc < 5 || !IS_KIND(argv[0], OBJ_TENSOR) || !IS_KIND(argv[1], OBJ_TENSOR)) return VAL_NIL;
    ObjTensor *a = AS_TENSOR(argv[0]), *b = AS_TENSOR(argv[1]);
    size_t m = (size_t)as_num(argv[2]), k = (size_t)as_num(argv[3]), n = (size_t)as_num(argv[4]);
    if (a->len < m * k || b->len < k * n) return VAL_NIL;
    ObjTensor *c = new_tensor(m * n, 0.0);
    int nt = nx_cpu_cores();
    if (nt > 8) nt = 8;
    if ((size_t)nt > m) nt = (int)m;
    if (nt <= 1 || (uint64_t)m * k * n < 500000ULL) {
        MatMulTask t0 = { a->data, b->data, c->data, 0, m, k, n };
        matmul_slice(&t0);
        return OBJ_VAL(c);
    }
    MatMulTask tasks[8];
#ifdef _WIN32
    HANDLE ths[8];
#else
    pthread_t ths[8];
#endif
    size_t step = (m + (size_t)nt - 1) / (size_t)nt;
    int launched = 0;
    for (int ti = 0; ti < nt; ti++) {
        size_t m0 = (size_t)ti * step;
        if (m0 >= m) break;
        size_t m1 = m0 + step;
        if (m1 > m) m1 = m;
        tasks[launched] = (MatMulTask){ a->data, b->data, c->data, m0, m1, k, n };
#ifdef _WIN32
        ths[launched] = CreateThread(NULL, 0, matmul_worker, &tasks[launched], 0, NULL);
#else
        pthread_create(&ths[launched], NULL, matmul_worker, &tasks[launched]);
#endif
        launched++;
    }
#ifdef _WIN32
    WaitForMultipleObjects((DWORD)launched, ths, TRUE, INFINITE);
    for (int ti = 0; ti < launched; ti++) CloseHandle(ths[ti]);
#else
    for (int ti = 0; ti < launched; ti++) pthread_join(ths[ti], NULL);
#endif
    return OBJ_VAL(c);
}

static Val bi_cpu_cores(int argc, Val *argv) {
    (void)argc;
    (void)argv;
    return num_val((double)nx_cpu_cores());
}

/* Native TLS 1.3 HTTPS / HTTP Client (`https_request`, `http_get`, `http_post`) */
static Val bi_https_request(int argc, Val *argv) {
    if (argc < 2) return VAL_NIL;
    ObjStr *method = val_to_str(argv[0]);
    ObjStr *url = val_to_str(argv[1]);
    ObjStr *body = argc >= 3 ? val_to_str(argv[2]) : cstr("");
    ObjStr *ctype = argc >= 4 ? val_to_str(argv[3]) : cstr("application/json");
    bool is_https = true;
    const char *p = url->chars;
    if (strncmp(p, "https://", 8) == 0) {
        is_https = true;
        p += 8;
    } else if (strncmp(p, "http://", 7) == 0) {
        is_https = false;
        p += 7;
    }

    char host[256] = {0};
    int port = is_https ? 443 : 80;
    const char *slash = strchr(p, '/');
    const char *path = slash ? slash : "/";
    size_t hlen = slash ? (size_t)(slash - p) : strlen(p);
    if (hlen >= sizeof(host)) hlen = sizeof(host) - 1;
    memcpy(host, p, hlen);
    host[hlen] = '\0';
    char *colon = strchr(host, ':');
    if (colon) {
        *colon = '\0';
        port = atoi(colon + 1);
    }

    int status = 0;
    SB resp;
    sb_init(&resp, 1024);
#ifdef _WIN32
    wchar_t whost[256], wpath[1024], wmeth[32], whdr[256];
    MultiByteToWideChar(CP_UTF8, 0, host, -1, whost, 256);
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, 1024);
    MultiByteToWideChar(CP_UTF8, 0, method->chars, -1, wmeth, 32);
    char hline[256];
    snprintf(hline, sizeof(hline), "Content-Type: %s\r\n", ctype->chars);
    MultiByteToWideChar(CP_UTF8, 0, hline, -1, whdr, 256);

    HINTERNET hSess = WinHttpOpen(L"NEXUS/15.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (hSess) {
        HINTERNET hConn = WinHttpConnect(hSess, whost, (INTERNET_PORT)port, 0);
        if (hConn) {
            DWORD flags = is_https ? WINHTTP_FLAG_SECURE : 0;
            HINTERNET hReq = WinHttpOpenRequest(hConn, wmeth, wpath, NULL, WINHTTP_NO_REFERER,
                                                WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
            if (hReq) {
                DWORD blen = (DWORD)body->len;
                BOOL ok = WinHttpSendRequest(hReq, blen ? whdr : WINHTTP_NO_ADDITIONAL_HEADERS,
                                             blen ? (DWORD)-1 : 0,
                                             blen ? (LPVOID)body->chars : WINHTTP_NO_REQUEST_DATA,
                                             blen, blen, 0);
                if (ok && WinHttpReceiveResponse(hReq, NULL)) {
                    DWORD st = 0, ssz = sizeof(st);
                    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                        WINHTTP_HEADER_NAME_BY_INDEX, &st, &ssz, WINHTTP_NO_HEADER_INDEX);
                    status = (int)st;
                    DWORD avail = 0;
                    while (WinHttpQueryDataAvailable(hReq, &avail) && avail > 0) {
                        char *chunk = (char *)malloc(avail + 1);
                        DWORD rd = 0;
                        if (WinHttpReadData(hReq, chunk, avail, &rd) && rd > 0) sb_add(&resp, chunk, rd);
                        free(chunk);
                    }
                }
                WinHttpCloseHandle(hReq);
            }
            WinHttpCloseHandle(hConn);
        }
        WinHttpCloseHandle(hSess);
    }
#else
    (void)ctype;
    if (!is_https) {
        Val args[5] = { OBJ_VAL(method), OBJ_VAL(cstr(host)), num_val((double)port), OBJ_VAL(cstr(path)), OBJ_VAL(body) };
        free(resp.buf);
        return bi_http_request(5, args);
    }
    char cmd[1400];
    snprintf(cmd, sizeof(cmd), "curl -sS -X %s \"%s\"", method->chars, url->chars);
    FILE *pf = nx_popen(cmd, "r");
    if (pf) {
        char buf[2048];
        size_t rn;
        while ((rn = fread(buf, 1, sizeof(buf), pf)) > 0) sb_add(&resp, buf, rn);
        status = (nx_pclose(pf) == 0) ? 200 : 0;
    }
#endif
    vm.gc_lock++;
    ObjMap *out = new_map();
    map_set(out, cstr("status"), num_val((double)status));
    map_set(out, cstr("body"), OBJ_VAL(new_str(resp.buf, resp.len)));
    vm.gc_lock--;
    free(resp.buf);
    return OBJ_VAL(out);
}
static Val bi_http_get(int argc, Val *argv) {
    if (argc < 1) return VAL_NIL;
    Val args[2] = { OBJ_VAL(cstr("GET")), argv[0] };
    return bi_https_request(2, args);
}
static Val bi_http_post(int argc, Val *argv) {
    if (argc < 2) return VAL_NIL;
    Val args[3] = { OBJ_VAL(cstr("POST")), argv[0], argv[1] };
    return bi_https_request(3, args);
}

/* Native Binary Bytes Buffer Built-ins */
static Val bi_bytes_new(int argc, Val *argv) {
    size_t n = (argc >= 1 && IS_NUM(argv[0]) && as_num(argv[0]) > 0) ? (size_t)as_num(argv[0]) : 0;
    return OBJ_VAL(new_bytes(n));
}
static Val bi_bytes_from_str(int argc, Val *argv) {
    ObjStr *s = argc >= 1 ? val_to_str(argv[0]) : cstr("");
    ObjBytes *b = new_bytes(s->len);
    if (s->len) memcpy(b->data, s->chars, s->len);
    return OBJ_VAL(b);
}
static Val bi_bytes_to_str(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_BYTES)) return OBJ_VAL(cstr(""));
    ObjBytes *b = AS_BYTES(argv[0]);
    return OBJ_VAL(new_str((const char *)b->data, b->len));
}
static Val bi_bytes_read_file(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(new_bytes(0));
    size_t n = 0;
    char *raw = read_all_file(val_to_str(argv[0])->chars, &n);
    if (!raw) return OBJ_VAL(new_bytes(0));
    ObjBytes *b = new_bytes(n);
    if (n) memcpy(b->data, raw, n);
    free(raw);
    return OBJ_VAL(b);
}
static Val bi_bytes_write_file(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[1], OBJ_BYTES)) return VAL_FALSE;
    FILE *f = fopen(val_to_str(argv[0])->chars, "wb");
    if (!f) return VAL_FALSE;
    ObjBytes *b = AS_BYTES(argv[1]);
    fwrite(b->data, 1, b->len, f);
    fclose(f);
    return VAL_TRUE;
}
static Val bi_bytes_u32_le(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_BYTES)) return num_val(0);
    ObjBytes *b = AS_BYTES(argv[0]);
    size_t off = (size_t)as_num(argv[1]);
    if (off + 4 > b->len) return num_val(0);
    uint32_t v = (uint32_t)b->data[off] | ((uint32_t)b->data[off+1] << 8) |
                 ((uint32_t)b->data[off+2] << 16) | ((uint32_t)b->data[off+3] << 24);
    return num_val((double)v);
}

/* Native Zero-Dependency Regex Engine (^, $, ., *, +, ?, \d, \w, \s, [...], [^...]) */
static bool rx_match_atom(const char *p, size_t *plen, char c) {
    if (*p == '.') {
        *plen = 1;
        return c != '\n' && c != '\0';
    }
    if (*p == '\\' && p[1]) {
        *plen = 2;
        if (p[1] == 'd') return isdigit((unsigned char)c) != 0;
        if (p[1] == 'w') return isalnum((unsigned char)c) != 0 || c == '_';
        if (p[1] == 's') return isspace((unsigned char)c) != 0;
        return c == p[1];
    }
    if (*p == '[') {
        const char *q = p + 1;
        bool inv = false;
        if (*q == '^') {
            inv = true;
            q++;
        }
        bool hit = false;
        while (*q && *q != ']') {
            if (q[1] == '-' && q[2] && q[2] != ']') {
                if ((unsigned char)c >= (unsigned char)q[0] && (unsigned char)c <= (unsigned char)q[2]) hit = true;
                q += 3;
            } else {
                if (c == *q) hit = true;
                q++;
            }
        }
        *plen = (size_t)(q - p) + (*q == ']' ? 1 : 0);
        return inv ? !hit : hit;
    }
    *plen = 1;
    return c == *p;
}

static int g_rx_depth = 0;
static bool rx_here_impl(const char *pat, const char *txt, const char **end_out, int *steps);
static bool rx_here(const char *pat, const char *txt, const char **end_out, int *steps) {
    if (++(*steps) > 100000 || g_rx_depth > 180) return false;
    g_rx_depth++;
    bool ok = rx_here_impl(pat, txt, end_out, steps);
    g_rx_depth--;
    return ok;
}
static bool rx_here_impl(const char *pat, const char *txt, const char **end_out, int *steps) {
    if (*pat == '\0') {
        if (end_out) *end_out = txt;
        return true;
    }
    if (pat[0] == '$' && pat[1] == '\0') {
        if (*txt == '\0') {
            if (end_out) *end_out = txt;
            return true;
        }
        return false;
    }
    size_t alen = 1;
    if (*pat == '\\' && pat[1]) {
        alen = 2;
    } else if (*pat == '[') {
        const char *q = pat + 1;
        if (*q == '^') q++;
        while (*q && *q != ']') q++;
        alen = (size_t)(q - pat) + (*q == ']' ? 1 : 0);
    }
    char quant = pat[alen];
    if (quant == '{') {
        const char *qb = pat + alen + 1;
        char *qe = NULL;
        long lr1 = strtol(qb, &qe, 10); int min_r = (lr1 < 0) ? 0 : (lr1 > 4096 ? 4096 : (int)lr1);
        int max_r = min_r;
        if (qe && *qe == ',') {
            qb = qe + 1;
            if (*qb == '}') { max_r = 10000; qe = (char *)qb; }
            else { long lr2 = strtol(qb, &qe, 10); max_r = (lr2 < min_r) ? min_r : (lr2 > 4096 ? 4096 : (int)lr2); }
        }
        if (qe && *qe == '}') {
            const char *next_pat = qe + 1;
            const char *cur = txt;
            size_t tmp = 0;
            int cnt = 0;
            while (cnt < min_r) {
                if (!*cur || !rx_match_atom(pat, &tmp, *cur)) return false;
                cur++; cnt++;
            }
            const char *max_cur = cur;
            while (cnt < max_r && *max_cur && rx_match_atom(pat, &tmp, *max_cur)) { max_cur++; cnt++; }
            for (const char *try_p = max_cur; try_p >= cur; try_p--) {
                if (rx_here(next_pat, try_p, end_out, steps)) return true;
            }
            return false;
        }
    }
    if (quant == '*' || quant == '+' || quant == '?') {
        const char *next_pat = pat + alen + 1;
        if (quant == '?') {
            size_t tmp = 0;
            if (*txt && rx_match_atom(pat, &tmp, *txt) && rx_here(next_pat, txt + 1, end_out, steps)) return true;
            return rx_here(next_pat, txt, end_out, steps);
        }
        const char *cur = txt;
        size_t tmp = 0;
        if (quant == '+') {
            if (!*cur || !rx_match_atom(pat, &tmp, *cur)) return false;
            cur++;
        }
        const char *max_cur = cur;
        while (*max_cur && rx_match_atom(pat, &tmp, *max_cur)) max_cur++;
        for (const char *try_p = max_cur; try_p >= cur; try_p--) {
            if (rx_here(next_pat, try_p, end_out, steps)) return true;
        }
        return false;
    }
    size_t tmp = 0;
    if (*txt && rx_match_atom(pat, &tmp, *txt)) return rx_here(pat + alen, txt + 1, end_out, steps);
    return false;
}

static bool rx_search(const char *pat, const char *txt, const char **m_start, const char **m_end) {
    int steps = 0;
    g_rx_depth = 0;
    if (pat[0] == '^') {
        if (rx_here(pat + 1, txt, m_end, &steps)) {
            if (m_start) *m_start = txt;
            return true;
        }
        return false;
    }
    const char *p = txt;
    while (true) {
        if (rx_here(pat, p, m_end, &steps)) {
            if (m_start) *m_start = p;
            return true;
        }
        if (*p == '\0') break;
        p++;
    }
    return false;
}

static Val bi_regex_match(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    ObjStr *pat = val_to_str(argv[0]), *txt = val_to_str(argv[1]);
    return BOOL_VAL(rx_search(pat->chars, txt->chars, NULL, NULL));
}
static Val bi_regex_find(int argc, Val *argv) {
    if (argc < 2) return OBJ_VAL(cstr(""));
    ObjStr *pat = val_to_str(argv[0]), *txt = val_to_str(argv[1]);
    const char *ms = NULL, *me = NULL;
    if (rx_search(pat->chars, txt->chars, &ms, &me)) return OBJ_VAL(new_str(ms, (size_t)(me - ms)));
    return OBJ_VAL(cstr(""));
}

/* Raw SHA-256 + RFC-2104 HMAC-SHA256 + HS256 JWT Auth */
static void sha256_raw(const uint8_t *msg, size_t mlen, uint8_t out[32]) {
    static const uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    size_t plen = ((mlen + 9 + 63) / 64) * 64;
    uint8_t *buf = (uint8_t *)calloc(1, plen);
    if (mlen) memcpy(buf, msg, mlen);
    buf[mlen] = 0x80;
    uint64_t bits = (uint64_t)mlen * 8;
    for (int i = 0; i < 8; i++) buf[plen - 1 - i] = (uint8_t)((bits >> (i * 8)) & 0xFF);
    uint32_t H[8] = {0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
    for (size_t off = 0; off < plen; off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = ((uint32_t)buf[off+i*4]<<24)|((uint32_t)buf[off+i*4+1]<<16)|((uint32_t)buf[off+i*4+2]<<8)|buf[off+i*4+3];
        for (int i = 16; i < 64; i++) w[i] = w[i-16] + (ror32(w[i-15],7)^ror32(w[i-15],18)^(w[i-15]>>3)) + w[i-7] + (ror32(w[i-2],17)^ror32(w[i-2],19)^(w[i-2]>>10));
        uint32_t a=H[0],b=H[1],c=H[2],d=H[3],e=H[4],f=H[5],g=H[6],h=H[7];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = h + (ror32(e,6)^ror32(e,11)^ror32(e,25)) + ((e&f)^(~e&g)) + K[i] + w[i];
            uint32_t t2 = (ror32(a,2)^ror32(a,13)^ror32(a,22)) + ((a&b)^(a&c)^(b&c));
            h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
        }
        H[0]+=a; H[1]+=b; H[2]+=c; H[3]+=d; H[4]+=e; H[5]+=f; H[6]+=g; H[7]+=h;
    }
    free(buf);
    for (int i = 0; i < 8; i++) {
        out[i*4]   = (uint8_t)(H[i] >> 24); out[i*4+1] = (uint8_t)(H[i] >> 16);
        out[i*4+2] = (uint8_t)(H[i] >> 8);  out[i*4+3] = (uint8_t)(H[i] & 0xFF);
    }
}

static void hmac_sha256_raw(const uint8_t *key, size_t klen, const uint8_t *msg, size_t mlen, uint8_t out[32]) {
    uint8_t kb[64] = {0};
    if (klen > 64) sha256_raw(key, klen, kb);
    else if (klen) memcpy(kb, key, klen);
    uint8_t *ibuf = (uint8_t *)malloc(64 + mlen);
    for (int i = 0; i < 64; i++) ibuf[i] = (uint8_t)(kb[i] ^ 0x36);
    if (mlen) memcpy(ibuf + 64, msg, mlen);
    uint8_t inner[32];
    sha256_raw(ibuf, 64 + mlen, inner);
    free(ibuf);
    uint8_t obuf[96];
    for (int i = 0; i < 64; i++) obuf[i] = (uint8_t)(kb[i] ^ 0x5c);
    memcpy(obuf + 64, inner, 32);
    sha256_raw(obuf, 96, out);
}

static ObjStr *b64url_enc_raw(const uint8_t *d, size_t n) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    SB sb; sb_init(&sb, ((n + 2) / 3) * 4 + 4);
    for (size_t i = 0; i < n; i += 3) {
        uint32_t b0 = d[i], b1 = (i + 1 < n) ? d[i + 1] : 0, b2 = (i + 2 < n) ? d[i + 2] : 0;
        uint32_t t = (b0 << 16) | (b1 << 8) | b2;
        char q[4] = { T[(t >> 18) & 63], T[(t >> 12) & 63], T[(t >> 6) & 63], T[t & 63] };
        sb_add(&sb, q, (i + 2 < n) ? 4 : (i + 1 < n) ? 3 : 2);
    }
    ObjStr *r = new_str(sb.buf, sb.len);
    free(sb.buf);
    return r;
}

static Val bi_hmac_sha256(int argc, Val *argv) {
    if (argc < 2) return OBJ_VAL(cstr(""));
    ObjStr *k = val_to_str(argv[0]), *m = val_to_str(argv[1]);
    uint8_t mac[32];
    hmac_sha256_raw((const uint8_t *)k->chars, k->len, (const uint8_t *)m->chars, m->len, mac);
    char hex[65];
    for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", mac[i]);
    return OBJ_VAL(new_str(hex, 64));
}

static Val bi_jwt_sign(int argc, Val *argv) {
    if (argc < 2) return OBJ_VAL(cstr(""));
    vm.gc_lock++;
    const char *hdr = "{\"alg\":\"HS256\",\"typ\":\"JWT\"}";
    ObjStr *h64 = b64url_enc_raw((const uint8_t *)hdr, strlen(hdr));
    Val pjson = bi_json_stringify(1, &argv[0]);
    ObjStr *ps = AS_STR(pjson);
    ObjStr *p64 = b64url_enc_raw((const uint8_t *)ps->chars, ps->len);
    ObjStr *sec = val_to_str(argv[1]);
    SB si; sb_init(&si, h64->len + p64->len + 64);
    sb_add(&si, h64->chars, h64->len); sb_cstr(&si, "."); sb_add(&si, p64->chars, p64->len);
    uint8_t mac[32];
    hmac_sha256_raw((const uint8_t *)sec->chars, sec->len, (const uint8_t *)si.buf, si.len, mac);
    ObjStr *s64 = b64url_enc_raw(mac, 32);
    sb_cstr(&si, "."); sb_add(&si, s64->chars, s64->len);
    ObjStr *tok = new_str(si.buf, si.len);
    free(si.buf);
    vm.gc_lock--;
    return OBJ_VAL(tok);
}

static Val bi_jwt_verify(int argc, Val *argv) {
    if (argc < 2) return VAL_NIL;
    ObjStr *tok = val_to_str(argv[0]), *sec = val_to_str(argv[1]);
    const char *d1 = strchr(tok->chars, '.');
    const char *d2 = d1 ? strchr(d1 + 1, '.') : NULL;
    if (!d1 || !d2) return VAL_NIL;
    size_t si_len = (size_t)(d2 - tok->chars);
    uint8_t mac[32];
    hmac_sha256_raw((const uint8_t *)sec->chars, sec->len, (const uint8_t *)tok->chars, si_len, mac);
    vm.gc_lock++;
    ObjStr *want = b64url_enc_raw(mac, 32);
    const char *got = d2 + 1;
    if (strlen(got) != want->len || memcmp(got, want->chars, want->len) != 0) {
        vm.gc_lock--;
        return VAL_NIL;
    }
    size_t plen = (size_t)(d2 - (d1 + 1));
    size_t pad = (4 - (plen % 4)) % 4;
    char *std_b64 = (char *)malloc(plen + pad + 1);
    for (size_t i = 0; i < plen; i++) {
        char c = d1[1 + i];
        std_b64[i] = (c == '-') ? '+' : (c == '_') ? '/' : c;
    }
    for (size_t i = 0; i < pad; i++) std_b64[plen + i] = '=';
    std_b64[plen + pad] = '\0';
    Val b64v_arg = OBJ_VAL(new_str(std_b64, plen + pad));
    free(std_b64);
    Val dec = bi_b64_dec(1, &b64v_arg);
    const char *jp = AS_STR(dec)->chars;
    Val out = jval(&jp);
    vm.gc_lock--;
    return out;
}

/* Compact RFC-3174 SHA-1 + Native RFC-6455 WebSocket Server & Client (`ws_serve`, `ws_exchange`) */
static uint32_t rol32(uint32_t x, uint32_t n) { return (x << n) | (x >> (32 - n)); }
static void sha1_raw(const uint8_t *msg, size_t mlen, uint8_t out[20]) {
    size_t plen = ((mlen + 9 + 63) / 64) * 64;
    uint8_t *buf = (uint8_t *)calloc(1, plen);
    if (mlen) memcpy(buf, msg, mlen);
    buf[mlen] = 0x80;
    uint64_t bits = (uint64_t)mlen * 8;
    for (int i = 0; i < 8; i++) buf[plen - 1 - i] = (uint8_t)((bits >> (i * 8)) & 0xFF);
    uint32_t H[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    for (size_t off = 0; off < plen; off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++) w[i] = ((uint32_t)buf[off+i*4]<<24)|((uint32_t)buf[off+i*4+1]<<16)|((uint32_t)buf[off+i*4+2]<<8)|buf[off+i*4+3];
        for (int i = 16; i < 80; i++) w[i] = rol32(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
        uint32_t a=H[0], b=H[1], c=H[2], d=H[3], e=H[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20)      { f = (b & c) | ((~b) & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d;            k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else             { f = b ^ c ^ d;            k = 0xCA62C1D6; }
            uint32_t tmp = rol32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol32(b, 30); b = a; a = tmp;
        }
        H[0]+=a; H[1]+=b; H[2]+=c; H[3]+=d; H[4]+=e;
    }
    free(buf);
    for (int i = 0; i < 5; i++) {
        out[i*4]=(uint8_t)(H[i]>>24); out[i*4+1]=(uint8_t)(H[i]>>16);
        out[i*4+2]=(uint8_t)(H[i]>>8); out[i*4+3]=(uint8_t)(H[i]&0xFF);
    }
}

static bool ws_send_frame(nx_sock_t s, const char *data, size_t len, bool mask) {
    uint8_t hdr[14]; size_t hl = 2;
    hdr[0] = 0x81; /* FIN + text */
    uint8_t mbit = mask ? 0x80 : 0x00;
    if (len < 126) { hdr[1] = (uint8_t)(mbit | len); }
    else if (len < 65536) { hdr[1] = (uint8_t)(mbit | 126); hdr[2] = (uint8_t)(len >> 8); hdr[3] = (uint8_t)(len & 0xFF); hl = 4; }
    else return false;
    uint8_t mkey[4] = {0x37, 0xFA, 0x21, 0x3D};
    if (mask) { memcpy(hdr + hl, mkey, 4); hl += 4; }
    if (send(s, (const char *)hdr, (int)hl, 0) <= 0) return false;
    if (len > 0) {
        if (mask) {
            uint8_t *mb = (uint8_t *)malloc(len);
            for (size_t i = 0; i < len; i++) mb[i] = (uint8_t)(data[i] ^ mkey[i & 3]);
            int ok = send(s, (const char *)mb, (int)len, 0);
            free(mb);
            return ok > 0;
        }
        return send(s, data, (int)len, 0) > 0;
    }
    return true;
}

static char *ws_recv_frame(nx_sock_t s, size_t *out_len) {
    uint8_t hdr[2];
    if (recv(s, (char *)hdr, 2, 0) != 2) return NULL;
    if ((hdr[0] & 0x0F) == 0x08) return NULL; /* close frame */
    bool masked = (hdr[1] & 0x80) != 0;
    size_t plen = (size_t)(hdr[1] & 0x7F);
    if (plen == 126) {
        uint8_t ex[2]; if (recv(s, (char *)ex, 2, 0) != 2) return NULL;
        plen = ((size_t)ex[0] << 8) | ex[1];
    } else if (plen == 127) return NULL;
    uint8_t mkey[4] = {0};
    if (masked && recv(s, (char *)mkey, 4, 0) != 4) return NULL;
    char *buf = (char *)malloc(plen + 1);
    size_t got = 0;
    while (got < plen) {
        int n = (int)recv(s, buf + got, (int)(plen - got), 0);
        if (n <= 0) { free(buf); return NULL; }
        got += (size_t)n;
    }
    if (masked) { for (size_t i = 0; i < plen; i++) buf[i] = (char)(buf[i] ^ mkey[i & 3]); }
    buf[plen] = '\0';
    if (out_len) *out_len = plen;
    return buf;
}

static Val bi_ws_serve(int argc, Val *argv) {
    if (argc < 3) return num_val(-1);
    int port = (int)as_num(argv[0]), max_msgs = (int)as_num(argv[1]);
    Val handler = argv[2];
    if (IS_KIND(handler, OBJ_STR)) {
        Val fn = VAL_NIL;
        if (!map_get(vm.globals, AS_STR(handler), &fn)) return num_val(-4);
        handler = fn;
    }
    nx_net_init();
    nx_sock_t srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == NX_BAD_SOCK) return num_val(-1);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port); sa.sin_addr.s_addr = INADDR_ANY;
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(srv, 16) != 0) { nx_close_sock(srv); return num_val(-2); }

    Val *hroot = vm.sp;
    *vm.sp++ = handler;
    int handled = 0;
    while (max_msgs <= 0 || handled < max_msgs) {
        nx_unlock(&g_vm_lock);
        nx_sock_t cli = accept(srv, NULL, NULL);
        if (cli == NX_BAD_SOCK) { nx_lock(&g_vm_lock); break; }
        char hbuf[4096]; int got = (int)recv(cli, hbuf, sizeof(hbuf) - 1, 0);
        if (got > 0) {
            hbuf[got] = '\0';
            char *kp = strstr(hbuf, "Sec-WebSocket-Key:");
            if (!kp) kp = strstr(hbuf, "sec-websocket-key:");
            if (kp) {
                kp += 18;
                while (*kp == ' ') kp++;
                char key[128] = {0}; int ki = 0;
                while (*kp && *kp != '\r' && *kp != '\n' && ki < 120) key[ki++] = *kp++;
                char concat[256];
                snprintf(concat, sizeof(concat), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
                uint8_t digest[20];
                sha1_raw((const uint8_t *)concat, strlen(concat), digest);
                static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
                char acc[40]; int ai = 0;
                for (int i = 0; i < 20; i += 3) {
                    uint32_t v = ((uint32_t)digest[i] << 16) | ((i+1<20?(uint32_t)digest[i+1]:0) << 8) | (i+2<20?(uint32_t)digest[i+2]:0);
                    acc[ai++] = B64[(v>>18)&63]; acc[ai++] = B64[(v>>12)&63];
                    acc[ai++] = (i+1<20) ? B64[(v>>6)&63] : '='; acc[ai++] = (i+2<20) ? B64[v&63] : '=';
                }
                acc[ai] = '\0';
                char resp[256];
                snprintf(resp, sizeof(resp), "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", acc);
                send(cli, resp, (int)strlen(resp), 0);

                while (max_msgs <= 0 || handled < max_msgs) {
                    size_t mlen = 0;
                    char *msg = ws_recv_frame(cli, &mlen);
                    if (!msg) break;
                    nx_lock(&g_vm_lock);
                    Val marg = OBJ_VAL(new_str(msg, mlen)), out = VAL_NIL;
                    free(msg);
                    vm_call_sync(handler, 1, &marg, &out);
                    ObjStr *rs = val_to_str(out);
                    char *reply = nx_strdup(rs->chars);
                    size_t rlen = rs->len;
                    nx_unlock(&g_vm_lock);
                    ws_send_frame(cli, reply, rlen, false);
                    free(reply);
                    handled++;
                }
            }
        }
        nx_close_sock(cli);
        nx_lock(&g_vm_lock);
    }
    vm.sp = hroot;
    nx_close_sock(srv);
    return num_val((double)handled);
}

static Val bi_ws_exchange(int argc, Val *argv) {
    if (argc < 4) return OBJ_VAL(cstr(""));
    ObjStr *host = val_to_str(argv[0]), *path = val_to_str(argv[2]), *msg = val_to_str(argv[3]);
    int port = (int)as_num(argv[1]);
    nx_net_init();
    nx_unlock(&g_vm_lock);
    nx_sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == NX_BAD_SOCK) { nx_lock(&g_vm_lock); return OBJ_VAL(cstr("")); }
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = (uint32_t)inet_addr(host->chars);
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0) { nx_close_sock(s); nx_lock(&g_vm_lock); return OBJ_VAL(cstr("")); }
    char hs[512];
    snprintf(hs, sizeof(hs), "GET %s HTTP/1.1\r\nHost: %s:%d\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n",
             path->chars, host->chars, port);
    send(s, hs, (int)strlen(hs), 0);
    char hresp[1024]; int rg = (int)recv(s, hresp, sizeof(hresp) - 1, 0);
    if (rg <= 0 || !strstr(hresp, "101")) { nx_close_sock(s); nx_lock(&g_vm_lock); return OBJ_VAL(cstr("")); }
    ws_send_frame(s, msg->chars, msg->len, true);
    size_t rlen = 0;
    char *reply = ws_recv_frame(s, &rlen);
    nx_close_sock(s);
    nx_lock(&g_vm_lock);
    if (!reply) return OBJ_VAL(cstr(""));
    ObjStr *r = new_str(reply, rlen);
    free(reply);
    return OBJ_VAL(r);
}

/* Indexed Persistent KV Store (`kv_open`, `kv_set`, `kv_get`, `kv_del`, `kv_save`) */
static Val bi_kv_open(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(new_map());
    size_t n = 0; char *b = read_all_file(val_to_str(argv[0])->chars, &n);
    if (!b) return OBJ_VAL(new_map());
    vm.gc_lock++;
    const char *p = b;
    Val v = jval(&p);
    free(b);
    vm.gc_lock--;
    return IS_KIND(v, OBJ_MAP) ? v : OBJ_VAL(new_map());
}
static Val bi_kv_set(int argc, Val *argv) {
    if (argc >= 3 && IS_KIND(argv[0], OBJ_MAP)) { map_set(AS_MAP(argv[0]), val_to_str(argv[1]), argv[2]); return VAL_TRUE; }
    return VAL_FALSE;
}
static Val bi_kv_get(int argc, Val *argv) {
    if (argc >= 2 && IS_KIND(argv[0], OBJ_MAP)) {
        Val v = VAL_NIL;
        if (map_get(AS_MAP(argv[0]), val_to_str(argv[1]), &v)) return v;
    }
    return argc >= 3 ? argv[2] : VAL_NIL;
}
static Val bi_kv_del(int argc, Val *argv) {
    if (argc >= 2 && IS_KIND(argv[0], OBJ_MAP)) return BOOL_VAL(map_del(AS_MAP(argv[0]), val_to_str(argv[1])));
    return VAL_FALSE;
}
static Val bi_kv_save(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_MAP)) return VAL_FALSE;
    Val js = bi_json_stringify(1, &argv[0]);
    Val args[2] = { argv[1], js };
    return bi_write_file(2, args);
}

/* Zero-Dependency Embedded Relational SQL Engine v23 (CREATE INDEX O(1), GROUP BY, BEGIN/COMMIT/ROLLBACK, JOIN, Aggregates, LIKE) */
typedef struct { char txt[128]; bool is_str; bool is_num; bool is_param; double num; Val param_val; } SqlTok;
typedef struct { SqlTok items[256]; int len; } SqlToks;

static bool sql_kw(const SqlTok *t, const char *kw) {
    if (t->is_str || t->is_num) return false;
    const char *a = t->txt, *b = kw;
    while (*a && *b) { if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) return false; a++; b++; }
    return *a == '\0' && *b == '\0';
}

static void sql_lex(const char *q, SqlToks *out) {
    out->len = 0;
    const char *p = q;
    while (*p && out->len < 255) {
        while (*p && (isspace((unsigned char)*p) || *p == ';')) p++;
        if (!*p) break;
        SqlTok tk; memset(&tk, 0, sizeof(tk));
        if (*p == '\'' || *p == '"') {
            char qch = *p++;
            int i = 0;
            while (*p && *p != qch && i < 126) {
                if (*p == '\\' && p[1]) p++;
                tk.txt[i++] = *p++;
            }
            if (*p == qch) p++;
            tk.txt[i] = '\0'; tk.is_str = true;
            out->items[out->len++] = tk;
            continue;
        }
        if (isdigit((unsigned char)*p) || (*p == '-' && isdigit((unsigned char)p[1]))) {
            char *end = NULL;
            tk.num = strtod(p, &end);
            size_t l = (size_t)(end - p);
            if (l > 126) l = 126;
            memcpy(tk.txt, p, l); tk.txt[l] = '\0'; tk.is_num = true;
            out->items[out->len++] = tk;
            p = end;
            continue;
        }
        if (isalpha((unsigned char)*p) || *p == '_') {
            int i = 0;
            while ((isalnum((unsigned char)*p) || *p == '_' || *p == '.') && i < 126) tk.txt[i++] = *p++;
            tk.txt[i] = '\0';
            out->items[out->len++] = tk;
            continue;
        }
        if ((p[0]=='!' && p[1]=='=') || (p[0]=='<' && p[1]=='>') || (p[0]=='<' && p[1]=='=') || (p[0]=='>' && p[1]=='=')) {
            tk.txt[0] = p[0]; tk.txt[1] = p[1]; tk.txt[2] = '\0';
            out->items[out->len++] = tk; p += 2; continue;
        }
        tk.txt[0] = *p++; tk.txt[1] = '\0';
        out->items[out->len++] = tk;
    }
}

static Val sql_tok_to_val(const SqlTok *t) {
    if (t->is_param) return t->param_val;
    if (t->is_str) return OBJ_VAL(cstr(t->txt));
    if (t->is_num) return num_val(t->num);
    if (sql_kw(t, "TRUE"))  return VAL_TRUE;
    if (sql_kw(t, "FALSE")) return VAL_FALSE;
    if (sql_kw(t, "NULL"))  return VAL_NIL;
    return OBJ_VAL(cstr(t->txt));
}

static int sql_val_cmp(Val a, Val b) {
    if (IS_NUM(a) && IS_NUM(b)) { double da = as_num(a), db = as_num(b); return (da < db) ? -1 : (da > db) ? 1 : 0; }
    if (IS_KIND(a, OBJ_STR) && IS_KIND(b, OBJ_STR)) return strcmp(AS_STR(a)->chars, AS_STR(b)->chars);
    return 0;
}

static bool sql_get_col(ObjMap *row, const char *col, Val *out) {
    if (map_get(row, cstr(col), out)) return true;
    const char *dot = strchr(col, '.');
    if (dot && map_get(row, cstr(dot + 1), out)) return true;
    return false;
}

static bool sql_like_match(const char *pat, const char *str) {
    if (*pat == '\0') return *str == '\0';
    if (*pat == '%') {
        while (*pat == '%') pat++;
        if (*pat == '\0') return true;
        while (*str) { if (sql_like_match(pat, str)) return true; str++; }
        return sql_like_match(pat, str);
    }
    if (*str && (*pat == '_' || tolower((unsigned char)*pat) == tolower((unsigned char)*str)))
        return sql_like_match(pat + 1, str + 1);
    return false;
}

typedef struct { char col[128]; char op[8]; Val val; } SqlCond;

static bool sql_row_matches(ObjMap *row, const SqlCond *conds, int ccnt) {
    for (int i = 0; i < ccnt; i++) {
        Val fv = VAL_NIL;
        sql_get_col(row, conds[i].col, &fv);
        const char *op = conds[i].op;
        Val rv = conds[i].val;
        bool ok = false;
        if (strcmp(op, "=") == 0) ok = val_eq(fv, rv);
        else if (strcmp(op, "!=") == 0 || strcmp(op, "<>") == 0) ok = !val_eq(fv, rv);
        else if (strcmp(op, "<") == 0)  ok = sql_val_cmp(fv, rv) < 0;
        else if (strcmp(op, "<=") == 0) ok = sql_val_cmp(fv, rv) <= 0;
        else if (strcmp(op, ">") == 0)  ok = sql_val_cmp(fv, rv) > 0;
        else if (strcmp(op, ">=") == 0) ok = sql_val_cmp(fv, rv) >= 0;
        else if (strcmp(op, "LIKE") == 0) ok = sql_like_match(val_to_str(rv)->chars, val_to_str(fv)->chars);
        if (!ok) return false;
    }
    return true;
}

static int sql_parse_where(const SqlToks *ts, int pos, SqlCond *conds, int max_c, int *out_cnt) {
    *out_cnt = 0;
    if (pos < ts->len && sql_kw(&ts->items[pos], "WHERE")) {
        pos++;
        while (pos + 2 < ts->len && *out_cnt < max_c) {
            SqlCond cd; memset(&cd, 0, sizeof(cd));
            snprintf(cd.col, sizeof(cd.col), "%s", ts->items[pos].txt);
            if (sql_kw(&ts->items[pos + 1], "LIKE")) snprintf(cd.op, sizeof(cd.op), "LIKE");
            else snprintf(cd.op, sizeof(cd.op), "%s", ts->items[pos + 1].txt);
            cd.val = sql_tok_to_val(&ts->items[pos + 2]);
            conds[(*out_cnt)++] = cd;
            pos += 3;
            if (pos < ts->len && sql_kw(&ts->items[pos], "AND")) pos++;
            else break;
        }
    }
    return pos;
}

static char g_sql_sort_col[128] = "";
static bool g_sql_sort_desc = false;
static int sql_row_qsort(const void *pa, const void *pb) {
    Val ra = *(const Val *)pa, rb = *(const Val *)pb;
    Val va = VAL_NIL, vb = VAL_NIL;
    if (IS_KIND(ra, OBJ_MAP)) sql_get_col(AS_MAP(ra), g_sql_sort_col, &va);
    if (IS_KIND(rb, OBJ_MAP)) sql_get_col(AS_MAP(rb), g_sql_sort_col, &vb);
    int c = sql_val_cmp(va, vb);
    return g_sql_sort_desc ? -c : c;
}

static void sql_drop_table_indexes(ObjMap *db, const char *tbl_name) {
    Val iv = VAL_NIL;
    if (!map_get(db, cstr("__sql_idx__"), &iv) || !IS_KIND(iv, OBJ_MAP)) return;
    ObjMap *idxs = AS_MAP(iv);
    char pfx[140];
    snprintf(pfx, sizeof(pfx), "%s.", tbl_name);
    size_t plen = strlen(pfx);
    for (size_t i = 0; i < idxs->cap; i++) {
        if (idxs->keys[i] && strncmp(idxs->keys[i]->chars, pfx, plen) == 0) {
            map_del(idxs, idxs->keys[i]);
        }
    }
}

typedef struct { char func[16]; char col[128]; char alias[128]; } SqlProjItem;

static ObjMap *sql_eval_agg_row(ObjList *rows, const SqlProjItem *projs, int pcnt) {
    ObjMap *agg = new_map();
    for (int pi = 0; pi < pcnt; pi++) {
        const char *fnm = projs[pi].func;
        if (!fnm[0]) {
            Val fv = VAL_NIL;
            if (rows->len > 0 && IS_KIND(rows->items[0], OBJ_MAP))
                sql_get_col(AS_MAP(rows->items[0]), projs[pi].col, &fv);
            map_set(agg, cstr(projs[pi].alias), fv);
        } else if (strcmp(fnm, "COUNT") == 0) {
            map_set(agg, cstr(projs[pi].alias), num_val((double)rows->len));
        } else {
            double sum = 0.0, mn = 1e308, mx = -1e308;
            size_t cnt = 0;
            for (size_t i = 0; i < rows->len; i++) {
                Val fv = VAL_NIL;
                if (sql_get_col(AS_MAP(rows->items[i]), projs[pi].col, &fv) && IS_NUM(fv)) {
                    double d = as_num(fv);
                    sum += d; if (d < mn) mn = d; if (d > mx) mx = d; cnt++;
                }
            }
            double v = 0.0;
            if (strcmp(fnm, "SUM") == 0) v = sum;
            else if (strcmp(fnm, "AVG") == 0) v = cnt ? (sum / (double)cnt) : 0.0;
            else if (strcmp(fnm, "MIN") == 0) v = cnt ? mn : 0.0;
            else if (strcmp(fnm, "MAX") == 0) v = cnt ? mx : 0.0;
            map_set(agg, cstr(projs[pi].alias), num_val(v));
        }
    }
    return agg;
}

static Val bi_sql_open(int argc, Val *argv) { return bi_kv_open(argc, argv); }
static Val bi_sql_save(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_MAP)) return VAL_FALSE;
    vm.gc_lock++;
    ObjMap *src = AS_MAP(argv[0]);
    ObjMap *clean = new_map();
    for (size_t i = 0; i < src->cap; i++) {
        if (src->keys[i] && strncmp(src->keys[i]->chars, "__sql_", 6) != 0)
            map_set(clean, src->keys[i], src->vals[i]);
    }
    Val cv = OBJ_VAL(clean);
    Val js = bi_json_stringify(1, &cv);
    Val args[2] = { argv[1], js };
    Val r = bi_write_file(2, args);
    vm.gc_lock--;
    return r;
}

static Val bi_sql_exec(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_MAP)) return VAL_NIL;
    ObjMap *db = AS_MAP(argv[0]);
    ObjStr *q = val_to_str(argv[1]);
    SqlToks ts; sql_lex(q->chars, &ts);
    if (ts.len < 1) return VAL_NIL;
    if (argc >= 3 && IS_KIND(argv[2], OBJ_LIST)) {
        ObjList *params = AS_LIST(argv[2]);
        size_t pidx = 0;
        for (int ti = 0; ti < ts.len && pidx < params->len; ti++) {
            if (!ts.items[ti].is_str && !ts.items[ti].is_num && strcmp(ts.items[ti].txt, "?") == 0) {
                ts.items[ti].is_param = true;
                ts.items[ti].param_val = params->items[pidx++];
            }
        }
    }

    vm.gc_lock++;
    Val ret = VAL_NIL;

    if (sql_kw(&ts.items[0], "BEGIN")) {
        ObjMap *snap = new_map();
        for (size_t i = 0; i < db->cap; i++) {
            if (db->keys[i] && strncmp(db->keys[i]->chars, "__sql_", 6) != 0)
                map_set(snap, db->keys[i], db->vals[i]);
        }
        Val sv = OBJ_VAL(snap);
        map_set(db, cstr("__sql_tx__"), bi_json_stringify(1, &sv));
        vm.gc_lock--;
        return VAL_TRUE;
    }
    if (sql_kw(&ts.items[0], "COMMIT")) {
        map_del(db, cstr("__sql_tx__"));
        vm.gc_lock--;
        return VAL_TRUE;
    }
    if (sql_kw(&ts.items[0], "ROLLBACK")) {
        Val tv = VAL_NIL;
        if (map_get(db, cstr("__sql_tx__"), &tv) && IS_KIND(tv, OBJ_STR)) {
            const char *jp = AS_STR(tv)->chars;
            Val parsed = jval(&jp);
            if (IS_KIND(parsed, OBJ_MAP)) {
                ObjMap *pm = AS_MAP(parsed);
                for (size_t i = 0; i < db->cap; i++) {
                    if (db->keys[i]) map_del(db, db->keys[i]);
                }
                for (size_t i = 0; i < pm->cap; i++) {
                    if (pm->keys[i]) map_set(db, pm->keys[i], pm->vals[i]);
                }
                ret = VAL_TRUE;
            }
        }
        vm.gc_lock--;
        return ret;
    }
    if (ts.len < 2) { vm.gc_lock--; return VAL_NIL; }

    if (sql_kw(&ts.items[0], "CREATE") && sql_kw(&ts.items[1], "INDEX")) {
        /* CREATE INDEX name ON table (col) */
        int pos = 2;
        while (pos < ts.len && !sql_kw(&ts.items[pos], "ON")) pos++;
        if (pos + 4 < ts.len && sql_kw(&ts.items[pos], "ON")) {
            const char *tn = ts.items[pos + 1].txt;
            const char *cn = (strcmp(ts.items[pos + 2].txt, "(") == 0) ? ts.items[pos + 3].txt : ts.items[pos + 2].txt;
            Val tv = VAL_NIL;
            if (map_get(db, cstr(tn), &tv) && IS_KIND(tv, OBJ_LIST)) {
                ObjList *tbl = AS_LIST(tv);
                Val iv = VAL_NIL;
                if (!map_get(db, cstr("__sql_idx__"), &iv) || !IS_KIND(iv, OBJ_MAP)) {
                    iv = OBJ_VAL(new_map());
                    map_set(db, cstr("__sql_idx__"), iv);
                }
                ObjMap *idx_root = AS_MAP(iv);
                ObjMap *bucket_map = new_map();
                for (size_t i = 0; i < tbl->len; i++) {
                    if (!IS_KIND(tbl->items[i], OBJ_MAP)) continue;
                    Val fv = VAL_NIL;
                    if (sql_get_col(AS_MAP(tbl->items[i]), cn, &fv)) {
                        ObjStr *ks = val_to_str(fv);
                        Val bv = VAL_NIL;
                        if (!map_get(bucket_map, ks, &bv) || !IS_KIND(bv, OBJ_LIST)) {
                            bv = OBJ_VAL(new_list(4));
                            map_set(bucket_map, ks, bv);
                        }
                        list_push(AS_LIST(bv), tbl->items[i]);
                    }
                }
                char ikey[256];
                snprintf(ikey, sizeof(ikey), "%s.%s", tn, cn);
                map_set(idx_root, cstr(ikey), OBJ_VAL(bucket_map));
                ret = VAL_TRUE;
            }
        }
    } else if (sql_kw(&ts.items[0], "CREATE") && sql_kw(&ts.items[1], "TABLE")) {
        int pos = 2;
        if (pos + 2 < ts.len && sql_kw(&ts.items[pos], "IF")) pos += 3;
        if (pos < ts.len) {
            ObjStr *tn = cstr(ts.items[pos].txt);
            Val ex = VAL_NIL;
            if (!map_get(db, tn, &ex)) map_set(db, tn, OBJ_VAL(new_list(16)));
            ret = VAL_TRUE;
        }
    } else if (sql_kw(&ts.items[0], "INSERT") && sql_kw(&ts.items[1], "INTO") && ts.len >= 5) {
        ObjStr *tn = cstr(ts.items[2].txt);
        Val tv = VAL_NIL;
        if (!map_get(db, tn, &tv) || !IS_KIND(tv, OBJ_LIST)) { tv = OBJ_VAL(new_list(16)); map_set(db, tn, tv); }
        ObjList *tbl = AS_LIST(tv);
        int pos = 3;
        char cols[32][128]; int ccnt = 0;
        if (pos < ts.len && strcmp(ts.items[pos].txt, "(") == 0) {
            pos++;
            while (pos < ts.len && strcmp(ts.items[pos].txt, ")") != 0) {
                if (strcmp(ts.items[pos].txt, ",") != 0 && ccnt < 32) snprintf(cols[ccnt++], 128, "%s", ts.items[pos].txt);
                pos++;
            }
            if (pos < ts.len) pos++;
        }
        if (pos < ts.len && sql_kw(&ts.items[pos], "VALUES")) pos++;
        if (pos < ts.len && strcmp(ts.items[pos].txt, "(") == 0) {
            pos++;
            ObjMap *row = new_map();
            int vi = 0;
            while (pos < ts.len && strcmp(ts.items[pos].txt, ")") != 0) {
                if (strcmp(ts.items[pos].txt, ",") != 0) {
                    if (vi < ccnt) map_set(row, cstr(cols[vi]), sql_tok_to_val(&ts.items[pos]));
                    vi++;
                }
                pos++;
            }
            list_push(tbl, OBJ_VAL(row));
            /* Keep any active indexes on this table up to date in O(1) */
            Val iv = VAL_NIL;
            if (map_get(db, cstr("__sql_idx__"), &iv) && IS_KIND(iv, OBJ_MAP)) {
                ObjMap *idxs = AS_MAP(iv);
                char pfx[140]; snprintf(pfx, sizeof(pfx), "%s.", tn->chars);
                size_t plen = strlen(pfx);
                for (size_t i = 0; i < idxs->cap; i++) {
                    if (idxs->keys[i] && strncmp(idxs->keys[i]->chars, pfx, plen) == 0 && IS_KIND(idxs->vals[i], OBJ_MAP)) {
                        const char *cn = idxs->keys[i]->chars + plen;
                        Val fv = VAL_NIL;
                        if (sql_get_col(row, cn, &fv)) {
                            ObjStr *ks = val_to_str(fv);
                            ObjMap *bm = AS_MAP(idxs->vals[i]);
                            Val bv = VAL_NIL;
                            if (!map_get(bm, ks, &bv) || !IS_KIND(bv, OBJ_LIST)) {
                                bv = OBJ_VAL(new_list(4));
                                map_set(bm, ks, bv);
                            }
                            list_push(AS_LIST(bv), OBJ_VAL(row));
                        }
                    }
                }
            }
            ret = num_val((double)tbl->len);
        }
    } else if (sql_kw(&ts.items[0], "SELECT")) {
        SqlProjItem projs[32]; int pcnt = 0; bool star = false, has_agg = false;
        int pos = 1;
        while (pos < ts.len && !sql_kw(&ts.items[pos], "FROM")) {
            if (strcmp(ts.items[pos].txt, ",") == 0) { pos++; continue; }
            if (strcmp(ts.items[pos].txt, "*") == 0) { star = true; pos++; continue; }
            if (pcnt < 32) {
                SqlProjItem pi; memset(&pi, 0, sizeof(pi));
                if (pos + 3 < ts.len && strcmp(ts.items[pos + 1].txt, "(") == 0 && strcmp(ts.items[pos + 3].txt, ")") == 0) {
                    snprintf(pi.func, sizeof(pi.func), "%s", ts.items[pos].txt);
                    for (char *ch = pi.func; *ch; ch++) *ch = (char)toupper((unsigned char)*ch);
                    snprintf(pi.col, sizeof(pi.col), "%s", ts.items[pos + 2].txt);
                    snprintf(pi.alias, sizeof(pi.alias), "%s", pi.func);
                    for (char *ch = pi.alias; *ch; ch++) *ch = (char)tolower((unsigned char)*ch);
                    has_agg = true;
                    pos += 4;
                } else {
                    snprintf(pi.col, sizeof(pi.col), "%s", ts.items[pos].txt);
                    const char *dot = strchr(pi.col, '.');
                    snprintf(pi.alias, sizeof(pi.alias), "%s", dot ? dot + 1 : pi.col);
                    pos++;
                }
                if (pos + 1 < ts.len && sql_kw(&ts.items[pos], "AS")) {
                    snprintf(pi.alias, sizeof(pi.alias), "%s", ts.items[pos + 1].txt);
                    pos += 2;
                }
                projs[pcnt++] = pi;
            } else pos++;
        }
        ObjList *out = new_list(16);
        if (pos + 1 < ts.len && sql_kw(&ts.items[pos], "FROM")) {
            char t1_name[128]; snprintf(t1_name, sizeof(t1_name), "%s", ts.items[pos + 1].txt);
            pos += 2;
            bool do_join = false;
            char t2_name[128] = "", jl_col[128] = "", jr_col[128] = "";
            if (pos < ts.len && (sql_kw(&ts.items[pos], "INNER") || sql_kw(&ts.items[pos], "JOIN"))) {
                if (sql_kw(&ts.items[pos], "INNER")) pos++;
                if (pos + 1 < ts.len && sql_kw(&ts.items[pos], "JOIN")) {
                    snprintf(t2_name, sizeof(t2_name), "%s", ts.items[pos + 1].txt);
                    pos += 2;
                    if (pos + 3 < ts.len && sql_kw(&ts.items[pos], "ON")) {
                        snprintf(jl_col, sizeof(jl_col), "%s", ts.items[pos + 1].txt);
                        snprintf(jr_col, sizeof(jr_col), "%s", ts.items[pos + 3].txt);
                        pos += 4;
                        do_join = true;
                    }
                }
            }
            SqlCond conds[8]; int ccnt = 0;
            pos = sql_parse_where(&ts, pos, conds, 8, &ccnt);
            char group_col[128] = "", order_col[128] = ""; bool desc = false; int lim = -1;
            if (pos + 2 < ts.len && sql_kw(&ts.items[pos], "GROUP") && sql_kw(&ts.items[pos + 1], "BY")) {
                snprintf(group_col, sizeof(group_col), "%s", ts.items[pos + 2].txt);
                pos += 3;
            }
            if (pos + 2 < ts.len && sql_kw(&ts.items[pos], "ORDER") && sql_kw(&ts.items[pos + 1], "BY")) {
                snprintf(order_col, sizeof(order_col), "%s", ts.items[pos + 2].txt);
                pos += 3;
                if (pos < ts.len && sql_kw(&ts.items[pos], "DESC")) { desc = true; pos++; }
                else if (pos < ts.len && sql_kw(&ts.items[pos], "ASC")) { pos++; }
            }
            if (pos + 1 < ts.len && sql_kw(&ts.items[pos], "LIMIT")) lim = (int)ts.items[pos + 1].num;

            Val tv1 = VAL_NIL;
            if (map_get(db, cstr(t1_name), &tv1) && IS_KIND(tv1, OBJ_LIST)) {
                ObjList *tbl1 = AS_LIST(tv1);
                ObjList *source_rows = tbl1;
                /* O(1) Index Acceleration for equality WHERE clauses */
                if (!do_join && ccnt >= 1 && strcmp(conds[0].op, "=") == 0) {
                    Val iv = VAL_NIL;
                    if (map_get(db, cstr("__sql_idx__"), &iv) && IS_KIND(iv, OBJ_MAP)) {
                        const char *dot = strchr(conds[0].col, '.');
                        const char *cn = dot ? dot + 1 : conds[0].col;
                        char ikey[256]; snprintf(ikey, sizeof(ikey), "%s.%s", t1_name, cn);
                        Val bmv = VAL_NIL;
                        if (map_get(AS_MAP(iv), cstr(ikey), &bmv) && IS_KIND(bmv, OBJ_MAP)) {
                            Val bv = VAL_NIL;
                            if (map_get(AS_MAP(bmv), val_to_str(conds[0].val), &bv) && IS_KIND(bv, OBJ_LIST)) {
                                source_rows = AS_LIST(bv);
                            } else {
                                source_rows = new_list(1);
                            }
                        }
                    }
                } else if (do_join) {
                    source_rows = new_list(16);
                    Val tv2 = VAL_NIL;
                    if (map_get(db, cstr(t2_name), &tv2) && IS_KIND(tv2, OBJ_LIST)) {
                        ObjList *tbl2 = AS_LIST(tv2);
                        for (size_t i = 0; i < tbl1->len; i++) {
                            if (!IS_KIND(tbl1->items[i], OBJ_MAP)) continue;
                            ObjMap *r1 = AS_MAP(tbl1->items[i]);
                            Val lv = VAL_NIL;
                            sql_get_col(r1, jl_col, &lv);
                            for (size_t j = 0; j < tbl2->len; j++) {
                                if (!IS_KIND(tbl2->items[j], OBJ_MAP)) continue;
                                ObjMap *r2 = AS_MAP(tbl2->items[j]);
                                Val rv = VAL_NIL;
                                sql_get_col(r2, jr_col, &rv);
                                if (val_eq(lv, rv)) {
                                    ObjMap *m = new_map();
                                    for (size_t k = 0; k < r1->cap; k++) {
                                        if (!r1->keys[k]) continue;
                                        map_set(m, r1->keys[k], r1->vals[k]);
                                        char qk[256]; snprintf(qk, sizeof(qk), "%s.%s", t1_name, r1->keys[k]->chars);
                                        map_set(m, cstr(qk), r1->vals[k]);
                                    }
                                    for (size_t k = 0; k < r2->cap; k++) {
                                        if (!r2->keys[k]) continue;
                                        map_set(m, r2->keys[k], r2->vals[k]);
                                        char qk[256]; snprintf(qk, sizeof(qk), "%s.%s", t2_name, r2->keys[k]->chars);
                                        map_set(m, cstr(qk), r2->vals[k]);
                                    }
                                    list_push(source_rows, OBJ_VAL(m));
                                }
                            }
                        }
                    }
                }
                for (size_t i = 0; i < source_rows->len; i++) {
                    if (!IS_KIND(source_rows->items[i], OBJ_MAP)) continue;
                    if (sql_row_matches(AS_MAP(source_rows->items[i]), conds, ccnt)) list_push(out, source_rows->items[i]);
                }
                if (group_col[0]) {
                    ObjMap *gmap = new_map();
                    ObjList *gorder = new_list(8);
                    for (size_t i = 0; i < out->len; i++) {
                        Val gv = VAL_NIL;
                        sql_get_col(AS_MAP(out->items[i]), group_col, &gv);
                        ObjStr *gk = val_to_str(gv);
                        Val bl = VAL_NIL;
                        if (!map_get(gmap, gk, &bl) || !IS_KIND(bl, OBJ_LIST)) {
                            bl = OBJ_VAL(new_list(4));
                            map_set(gmap, gk, bl);
                            list_push(gorder, bl);
                        }
                        list_push(AS_LIST(bl), out->items[i]);
                    }
                    ObjList *gout = new_list(gorder->len);
                    for (size_t i = 0; i < gorder->len; i++) {
                        list_push(gout, OBJ_VAL(sql_eval_agg_row(AS_LIST(gorder->items[i]), projs, pcnt)));
                    }
                    if (order_col[0] && gout->len > 1) {
                        snprintf(g_sql_sort_col, sizeof(g_sql_sort_col), "%s", order_col);
                        g_sql_sort_desc = desc;
                        qsort(gout->items, gout->len, sizeof(Val), sql_row_qsort);
                    }
                    if (lim >= 0 && (size_t)lim < gout->len) gout->len = (size_t)lim;
                    out = gout;
                } else if (has_agg) {
                    ObjList *aout = new_list(1);
                    list_push(aout, OBJ_VAL(sql_eval_agg_row(out, projs, pcnt)));
                    out = aout;
                } else {
                    if (order_col[0] && out->len > 1) {
                        snprintf(g_sql_sort_col, sizeof(g_sql_sort_col), "%s", order_col);
                        g_sql_sort_desc = desc;
                        qsort(out->items, out->len, sizeof(Val), sql_row_qsort);
                    }
                    if (lim >= 0 && (size_t)lim < out->len) out->len = (size_t)lim;
                    if (!star && pcnt > 0) {
                        ObjList *pout = new_list(out->len);
                        for (size_t i = 0; i < out->len; i++) {
                            ObjMap *src_r = AS_MAP(out->items[i]);
                            ObjMap *nr = new_map();
                            for (int pi = 0; pi < pcnt; pi++) {
                                Val fv = VAL_NIL;
                                if (sql_get_col(src_r, projs[pi].col, &fv)) map_set(nr, cstr(projs[pi].alias), fv);
                            }
                            list_push(pout, OBJ_VAL(nr));
                        }
                        out = pout;
                    }
                }
            }
        }
        ret = OBJ_VAL(out);
    } else if (sql_kw(&ts.items[0], "UPDATE") && ts.len >= 6) {
        ObjStr *tn = cstr(ts.items[1].txt);
        int pos = 2;
        if (pos < ts.len && sql_kw(&ts.items[pos], "SET")) pos++;
        char scols[16][128]; Val svals[16]; int scnt = 0;
        while (pos + 2 < ts.len && !sql_kw(&ts.items[pos], "WHERE") && scnt < 16) {
            snprintf(scols[scnt], 128, "%s", ts.items[pos].txt);
            svals[scnt] = sql_tok_to_val(&ts.items[pos + 2]);
            scnt++; pos += 3;
            if (pos < ts.len && strcmp(ts.items[pos].txt, ",") == 0) pos++;
        }
        SqlCond conds[8]; int ccnt = 0;
        sql_parse_where(&ts, pos, conds, 8, &ccnt);
        int updated = 0;
        Val tv = VAL_NIL;
        if (map_get(db, tn, &tv) && IS_KIND(tv, OBJ_LIST)) {
            ObjList *tbl = AS_LIST(tv);
            for (size_t i = 0; i < tbl->len; i++) {
                if (!IS_KIND(tbl->items[i], OBJ_MAP)) continue;
                ObjMap *row = AS_MAP(tbl->items[i]);
                if (sql_row_matches(row, conds, ccnt)) {
                    for (int si = 0; si < scnt; si++) map_set(row, cstr(scols[si]), svals[si]);
                    updated++;
                }
            }
            if (updated > 0) sql_drop_table_indexes(db, tn->chars);
        }
        ret = num_val((double)updated);
    } else if (sql_kw(&ts.items[0], "DELETE") && sql_kw(&ts.items[1], "FROM") && ts.len >= 3) {
        ObjStr *tn = cstr(ts.items[2].txt);
        SqlCond conds[8]; int ccnt = 0;
        sql_parse_where(&ts, 3, conds, 8, &ccnt);
        int deleted = 0;
        Val tv = VAL_NIL;
        if (map_get(db, tn, &tv) && IS_KIND(tv, OBJ_LIST)) {
            ObjList *tbl = AS_LIST(tv);
            size_t w = 0;
            for (size_t i = 0; i < tbl->len; i++) {
                if (IS_KIND(tbl->items[i], OBJ_MAP) && sql_row_matches(AS_MAP(tbl->items[i]), conds, ccnt)) deleted++;
                else tbl->items[w++] = tbl->items[i];
            }
            tbl->len = w;
            if (deleted > 0) sql_drop_table_indexes(db, tn->chars);
        }
        ret = num_val((double)deleted);
    }
    vm.gc_lock--;
    return ret;
}
/* OS CSPRNG + UUID v4 + RFC-8439 ChaCha20 + HMAC-SHA256 Authenticated Encryption */
static void nx_csprng(uint8_t *buf, size_t len) {
#ifdef _WIN32
    typedef BOOLEAN (WINAPI *RtlGenRandomFn)(PVOID, ULONG);
    static RtlGenRandomFn fn = NULL;
    if (!fn) {
        HMODULE h = LoadLibraryA("advapi32.dll");
        if (h) {
            FARPROC p = GetProcAddress(h, "SystemFunction036");
            memcpy(&fn, &p, sizeof(fn));
        }
    }
    if (fn && fn(buf, (ULONG)len)) return;
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) { size_t r = fread(buf, 1, len, f); fclose(f); if (r == len) return; }
#endif
    uint64_t s = (uint64_t)time(NULL) ^ (uint64_t)(uintptr_t)buf ^ 0x9E3779B97F4A7C15ULL;
    for (size_t i = 0; i < len; i++) { s = s * 6364136223846793005ULL + 1442695040888963407ULL; buf[i] = (uint8_t)(s >> 33); }
}

static uint32_t u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void chacha20_xor(const uint8_t key[32], const uint8_t nonce[12], uint32_t ctr, const uint8_t *in, uint8_t *out, size_t len) {
    uint32_t st[16] = {
        0x61707865, 0x3320646e, 0x79622d32, 0x6b206574,
        u32_le(key), u32_le(key+4), u32_le(key+8), u32_le(key+12),
        u32_le(key+16), u32_le(key+20), u32_le(key+24), u32_le(key+28),
        ctr, u32_le(nonce), u32_le(nonce+4), u32_le(nonce+8)
    };
    #define CC_QR(x,a,b,c,d) do { x[a]+=x[b]; x[d]=rol32(x[d]^x[a],16); x[c]+=x[d]; x[b]=rol32(x[b]^x[c],12); x[a]+=x[b]; x[d]=rol32(x[d]^x[a],8); x[c]+=x[d]; x[b]=rol32(x[b]^x[c],7); } while (0)
    size_t off = 0;
    while (off < len) {
        uint32_t x[16]; memcpy(x, st, 64);
        for (int r = 0; r < 10; r++) {
            CC_QR(x,0,4,8,12); CC_QR(x,1,5,9,13); CC_QR(x,2,6,10,14); CC_QR(x,3,7,11,15);
            CC_QR(x,0,5,10,15); CC_QR(x,1,6,11,12); CC_QR(x,2,7,8,13); CC_QR(x,3,4,9,14);
        }
        uint8_t ks[64];
        for (int i = 0; i < 16; i++) {
            uint32_t v = x[i] + st[i];
            ks[i*4]=(uint8_t)v; ks[i*4+1]=(uint8_t)(v>>8); ks[i*4+2]=(uint8_t)(v>>16); ks[i*4+3]=(uint8_t)(v>>24);
        }
        size_t chunk = (len - off < 64) ? (len - off) : 64;
        for (size_t i = 0; i < chunk; i++) out[off + i] = (uint8_t)(in[off + i] ^ ks[i]);
        off += chunk;
        st[12]++;
    }
    #undef CC_QR
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static Val bi_crypto_random_hex(int argc, Val *argv) {
    size_t n = (argc >= 1 && IS_NUM(argv[0]) && as_num(argv[0]) > 0) ? (size_t)as_num(argv[0]) : 16;
    if (n > 1024) n = 1024;
    uint8_t *raw = (uint8_t *)malloc(n);
    nx_csprng(raw, n);
    char *hex = (char *)malloc(n * 2 + 1);
    for (size_t i = 0; i < n; i++) snprintf(hex + i * 2, 3, "%02x", raw[i]);
    ObjStr *r = new_str(hex, n * 2);
    free(raw); free(hex);
    return OBJ_VAL(r);
}

static Val bi_uuid_v4(int argc, Val *argv) {
    (void)argc; (void)argv;
    uint8_t b[16]; nx_csprng(b, 16);
    b[6] = (uint8_t)((b[6] & 0x0F) | 0x40);
    b[8] = (uint8_t)((b[8] & 0x3F) | 0x80);
    char u[40];
    snprintf(u, sizeof(u), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[0],b[1],b[2],b[3], b[4],b[5], b[6],b[7], b[8],b[9], b[10],b[11],b[12],b[13],b[14],b[15]);
    return OBJ_VAL(new_str(u, 36));
}

static Val bi_crypto_encrypt(int argc, Val *argv) {
    if (argc < 2) return OBJ_VAL(cstr(""));
    ObjStr *pass = val_to_str(argv[0]), *plain = val_to_str(argv[1]);
    uint8_t ke[32], km[32], nonce[12];
    sha256_raw((const uint8_t *)pass->chars, pass->len, ke);
    SB ms; sb_init(&ms, pass->len + 8); sb_add(&ms, pass->chars, pass->len); sb_cstr(&ms, ":mac");
    sha256_raw((const uint8_t *)ms.buf, ms.len, km); free(ms.buf);
    nx_csprng(nonce, 12);
    size_t ct_len = plain->len;
    uint8_t *pkg = (uint8_t *)malloc(12 + 32 + ct_len);
    memcpy(pkg, nonce, 12);
    chacha20_xor(ke, nonce, 1, (const uint8_t *)plain->chars, pkg + 44, ct_len);
    uint8_t *mac_in = (uint8_t *)malloc(12 + ct_len);
    memcpy(mac_in, nonce, 12);
    if (ct_len) memcpy(mac_in + 12, pkg + 44, ct_len);
    hmac_sha256_raw(km, 32, mac_in, 12 + ct_len, pkg + 12);
    free(mac_in);
    size_t tot = 44 + ct_len;
    char *hex = (char *)malloc(tot * 2 + 1);
    for (size_t i = 0; i < tot; i++) snprintf(hex + i * 2, 3, "%02x", pkg[i]);
    ObjStr *res = new_str(hex, tot * 2);
    free(pkg); free(hex);
    return OBJ_VAL(res);
}

static Val bi_crypto_decrypt(int argc, Val *argv) {
    if (argc < 2) return VAL_NIL;
    ObjStr *pass = val_to_str(argv[0]), *hex = val_to_str(argv[1]);
    if (hex->len < 88 || (hex->len & 1)) return VAL_NIL;
    size_t tot = hex->len / 2;
    uint8_t *pkg = (uint8_t *)malloc(tot);
    for (size_t i = 0; i < tot; i++) {
        int hi = hex_nibble(hex->chars[i * 2]), lo = hex_nibble(hex->chars[i * 2 + 1]);
        if (hi < 0 || lo < 0) { free(pkg); return VAL_NIL; }
        pkg[i] = (uint8_t)((hi << 4) | lo);
    }
    uint8_t ke[32], km[32], want_mac[32];
    sha256_raw((const uint8_t *)pass->chars, pass->len, ke);
    SB ms; sb_init(&ms, pass->len + 8); sb_add(&ms, pass->chars, pass->len); sb_cstr(&ms, ":mac");
    sha256_raw((const uint8_t *)ms.buf, ms.len, km); free(ms.buf);
    size_t ct_len = tot - 44;
    uint8_t *mac_in = (uint8_t *)malloc(12 + ct_len);
    memcpy(mac_in, pkg, 12);
    if (ct_len) memcpy(mac_in + 12, pkg + 44, ct_len);
    hmac_sha256_raw(km, 32, mac_in, 12 + ct_len, want_mac);
    free(mac_in);
    uint8_t diff = 0;
    for (int i = 0; i < 32; i++) diff |= (uint8_t)(want_mac[i] ^ pkg[12 + i]);
    if (diff != 0) { free(pkg); return VAL_NIL; }
    char *pt = (char *)malloc(ct_len + 1);
    chacha20_xor(ke, pkg, 1, pkg + 44, (uint8_t *)pt, ct_len);
    pt[ct_len] = '\0';
    ObjStr *res = new_str(pt, ct_len);
    free(pkg); free(pt);
    return OBJ_VAL(res);
}

/* Wall-Clock UTC Time & Native CSV Parser/Serializer */
static Val bi_time_unix(int argc, Val *argv) { (void)argc; (void)argv; return num_val((double)time(NULL)); }
static Val bi_time_iso(int argc, Val *argv) {
    (void)argc; (void)argv;
    time_t now = time(NULL);
    struct tm *u = gmtime(&now);
    char buf[32];
    if (u) snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ", u->tm_year+1900, u->tm_mon+1, u->tm_mday, u->tm_hour, u->tm_min, u->tm_sec);
    else snprintf(buf, sizeof(buf), "1970-01-01T00:00:00Z");
    return OBJ_VAL(cstr(buf));
}
static Val bi_csv_parse(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(new_list(4));
    ObjStr *s = val_to_str(argv[0]);
    vm.gc_lock++;
    ObjList *rows = new_list(16);
    const char *p = s->chars;
    while (*p) {
        if (*p == '\r' || *p == '\n') { p++; continue; }
        ObjList *row = new_list(8);
        while (*p && *p != '\n' && *p != '\r') {
            SB cell; sb_init(&cell, 32);
            if (*p == '"') {
                p++;
                while (*p) {
                    if (*p == '"' && p[1] == '"') { sb_add(&cell, "\"", 1); p += 2; }
                    else if (*p == '"') { p++; break; }
                    else { sb_add(&cell, p, 1); p++; }
                }
            } else {
                while (*p && *p != ',' && *p != '\n' && *p != '\r') { sb_add(&cell, p, 1); p++; }
            }
            list_push(row, OBJ_VAL(new_str(cell.buf, cell.len)));
            free(cell.buf);
            if (*p == ',') p++;
        }
        list_push(rows, OBJ_VAL(row));
    }
    vm.gc_lock--;
    return OBJ_VAL(rows);
}
static Val bi_csv_stringify(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_LIST)) return OBJ_VAL(cstr(""));
    ObjList *rows = AS_LIST(argv[0]);
    SB sb; sb_init(&sb, 128);
    for (size_t i = 0; i < rows->len; i++) {
        if (!IS_KIND(rows->items[i], OBJ_LIST)) continue;
        ObjList *r = AS_LIST(rows->items[i]);
        for (size_t j = 0; j < r->len; j++) {
            if (j) sb_cstr(&sb, ",");
            ObjStr *cs = val_to_str(r->items[j]);
            bool q = (strchr(cs->chars, ',') || strchr(cs->chars, '"') || strchr(cs->chars, '\n'));
            if (q) sb_cstr(&sb, "\"");
            for (size_t k = 0; k < cs->len; k++) {
                if (cs->chars[k] == '"') sb_cstr(&sb, "\"\"");
                else sb_add(&sb, &cs->chars[k], 1);
            }
            if (q) sb_cstr(&sb, "\"");
        }
        sb_cstr(&sb, "\n");
    }
    ObjStr *res = new_str(sb.buf, sb.len);
    free(sb.buf);
    return OBJ_VAL(res);
}
/* Production Filesystem, Subprocess, Map & Functional List Stdlib */
static Val bi_fs_exists(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    FILE *f = fopen(val_to_str(argv[0])->chars, "rb");
    if (!f) return VAL_FALSE;
    fclose(f);
    return VAL_TRUE;
}
static Val bi_fs_mkdir(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    return BOOL_VAL(nx_mkdir(val_to_str(argv[0])->chars) == 0);
}
static Val bi_fs_remove(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    return BOOL_VAL(remove(val_to_str(argv[0])->chars) == 0);
}
static Val bi_fs_list(int argc, Val *argv) {
    const char *dir = argc >= 1 ? val_to_str(argv[0])->chars : ".";
    vm.gc_lock++;
    ObjList *out = new_list(16);
#ifdef _WIN32
    char pat[1024];
    snprintf(pat, sizeof(pat), "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (strcmp(fd.cFileName, ".") != 0 && strcmp(fd.cFileName, "..") != 0)
                list_push(out, OBJ_VAL(cstr(fd.cFileName)));
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d = opendir(dir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            if (strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0)
                list_push(out, OBJ_VAL(cstr(e->d_name)));
        }
        closedir(d);
    }
#endif
    vm.gc_lock--;
    return OBJ_VAL(out);
}
static Val bi_exec_capture(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr(""));
    FILE *p = nx_popen(val_to_str(argv[0])->chars, "r");
    if (!p) return OBJ_VAL(cstr(""));
    SB sb; sb_init(&sb, 256);
    char buf[1024]; size_t n;
    while ((n = fread(buf, 1, sizeof(buf), p)) > 0) sb_add(&sb, buf, n);
    nx_pclose(p);
    ObjStr *r = new_str(sb.buf, sb.len);
    free(sb.buf);
    return OBJ_VAL(r);
}
static Val bi_map_has(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    ObjMap *m = IS_KIND(argv[0], OBJ_MAP) ? AS_MAP(argv[0]) : (IS_KIND(argv[0], OBJ_INST) ? AS_INST(argv[0])->fields : NULL);
    if (!m) return VAL_FALSE;
    Val dummy = VAL_NIL;
    return BOOL_VAL(map_get(m, val_to_str(argv[1]), &dummy));
}
static Val bi_map_del(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    ObjMap *m = IS_KIND(argv[0], OBJ_MAP) ? AS_MAP(argv[0]) : (IS_KIND(argv[0], OBJ_INST) ? AS_INST(argv[0])->fields : NULL);
    if (!m) return VAL_FALSE;
    return BOOL_VAL(map_del(m, val_to_str(argv[1])));
}
static Val bi_list_slice(int argc, Val *argv) {
    if (argc < 3 || !IS_KIND(argv[0], OBJ_LIST)) return OBJ_VAL(new_list(4));
    ObjList *l = AS_LIST(argv[0]);
    int64_t a = (int64_t)as_num(argv[1]), b = (int64_t)as_num(argv[2]);
    if (a < 0) a += (int64_t)l->len;
    if (b < 0) b += (int64_t)l->len;
    if (a < 0) a = 0;
    if ((size_t)a > l->len) a = (int64_t)l->len;
    if (b < a) b = a;
    if ((size_t)b > l->len) b = (int64_t)l->len;
    vm.gc_lock++;
    ObjList *out = new_list((size_t)(b - a));
    for (int64_t i = a; i < b; i++) list_push(out, l->items[i]);
    vm.gc_lock--;
    return OBJ_VAL(out);
}
static int cmp_val_qsort(const void *pa, const void *pb) {
    Val a = *(const Val *)pa, b = *(const Val *)pb;
    if (IS_NUM(a) && IS_NUM(b)) { double da = as_num(a), db = as_num(b); return (da < db) ? -1 : (da > db) ? 1 : 0; }
    if (IS_KIND(a, OBJ_STR) && IS_KIND(b, OBJ_STR)) return strcmp(AS_STR(a)->chars, AS_STR(b)->chars);
    return 0;
}
static Val bi_list_sort(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_LIST)) return VAL_NIL;
    ObjList *l = AS_LIST(argv[0]);
    if (l->len > 1) qsort(l->items, l->len, sizeof(Val), cmp_val_qsort);
    return argv[0];
}
static Val bi_list_map(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_LIST)) return OBJ_VAL(new_list(4));
    ObjList *l = AS_LIST(argv[0]);
    ObjList *out = new_list(l->len);
    *vm.sp++ = OBJ_VAL(out);
    for (size_t i = 0; i < l->len; i++) {
        Val res = VAL_NIL, item = l->items[i];
        vm_call_sync(argv[1], 1, &item, &res);
        list_push(out, res);
    }
    vm.sp--;
    return OBJ_VAL(out);
}
static Val bi_list_filter(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_LIST)) return OBJ_VAL(new_list(4));
    ObjList *l = AS_LIST(argv[0]);
    ObjList *out = new_list(l->len);
    *vm.sp++ = OBJ_VAL(out);
    for (size_t i = 0; i < l->len; i++) {
        Val res = VAL_NIL, item = l->items[i];
        vm_call_sync(argv[1], 1, &item, &res);
        if (is_truthy(res)) list_push(out, item);
    }
    vm.sp--;
    return OBJ_VAL(out);
}

/* OS Environment & Path Stdlib (`env_get`, `env_set`, `cwd`, `path_join`, `path_base`, `path_dir`, `path_ext`) */

static Val bi_env_set(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    ObjStr *k = val_to_str(argv[0]), *v = val_to_str(argv[1]);
#ifdef _WIN32
    size_t sz = k->len + v->len + 2;
    char *kv = (char *)malloc(sz);
    snprintf(kv, sz, "%s=%s", k->chars, v->chars);
    int rc = _putenv(kv);
    free(kv);
    return BOOL_VAL(rc == 0);
#else
    return BOOL_VAL(setenv(k->chars, v->chars, 1) == 0);
#endif
}
static Val bi_cwd(int argc, Val *argv) {
    (void)argc; (void)argv;
    char buf[1024];
#ifdef _WIN32
    if (!_getcwd(buf, (int)sizeof(buf))) buf[0] = '\0';
#else
    if (!getcwd(buf, sizeof(buf))) buf[0] = '\0';
#endif
    return OBJ_VAL(cstr(buf));
}
static Val bi_path_join(int argc, Val *argv) {
    if (argc < 2) return argc == 1 ? OBJ_VAL(val_to_str(argv[0])) : OBJ_VAL(cstr(""));
    ObjStr *a = val_to_str(argv[0]), *b = val_to_str(argv[1]);
    SB sb; sb_init(&sb, a->len + b->len + 4);
    sb_add(&sb, a->chars, a->len);
    if (a->len > 0 && a->chars[a->len - 1] != '/' && a->chars[a->len - 1] != '\\') sb_add(&sb, "/", 1);
    const char *bp = b->chars;
    while (*bp == '/' || *bp == '\\') bp++;
    sb_cstr(&sb, bp);
    ObjStr *r = new_str(sb.buf, sb.len);
    free(sb.buf);
    return OBJ_VAL(r);
}
static Val bi_path_base(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]);
    const char *s1 = strrchr(s->chars, '/'), *s2 = strrchr(s->chars, '\\');
    const char *cut = s1 > s2 ? s1 : s2;
    return OBJ_VAL(cstr(cut ? cut + 1 : s->chars));
}
static Val bi_path_dir(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]);
    const char *s1 = strrchr(s->chars, '/'), *s2 = strrchr(s->chars, '\\');
    const char *cut = s1 > s2 ? s1 : s2;
    if (!cut) return OBJ_VAL(cstr("."));
    return OBJ_VAL(new_str(s->chars, (size_t)(cut - s->chars)));
}
static Val bi_path_ext(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]);
    const char *s1 = strrchr(s->chars, '/'), *s2 = strrchr(s->chars, '\\');
    const char *base = (s1 > s2 ? s1 : s2);
    base = base ? base + 1 : s->chars;
    const char *dot = strrchr(base, '.');
    return OBJ_VAL(cstr(dot ? dot : ""));
}

/* Full Math & CSPRNG Uniform Random Stdlib */
static Val bi_math_abs(int argc, Val *argv)   { return argc >= 1 ? num_val(fabs(as_num(argv[0]))) : num_val(0); }
static Val bi_math_sqrt(int argc, Val *argv)  { return argc >= 1 ? num_val(sqrt(as_num(argv[0]))) : num_val(0); }
static Val bi_math_pow(int argc, Val *argv)   { return argc >= 2 ? num_val(pow(as_num(argv[0]), as_num(argv[1]))) : num_val(0); }
static Val bi_math_sin(int argc, Val *argv)   { return argc >= 1 ? num_val(sin(as_num(argv[0]))) : num_val(0); }
static Val bi_math_cos(int argc, Val *argv)   { return argc >= 1 ? num_val(cos(as_num(argv[0]))) : num_val(0); }
static Val bi_math_tan(int argc, Val *argv)   { return argc >= 1 ? num_val(tan(as_num(argv[0]))) : num_val(0); }
static Val bi_math_log(int argc, Val *argv)   { return argc >= 1 ? num_val(log(as_num(argv[0]))) : num_val(0); }
static Val bi_math_exp(int argc, Val *argv)   { return argc >= 1 ? num_val(exp(as_num(argv[0]))) : num_val(0); }
static Val bi_math_floor(int argc, Val *argv) { return argc >= 1 ? num_val(floor(as_num(argv[0]))) : num_val(0); }
static Val bi_math_ceil(int argc, Val *argv)  { return argc >= 1 ? num_val(ceil(as_num(argv[0]))) : num_val(0); }
static Val bi_math_round(int argc, Val *argv) { return argc >= 1 ? num_val(round(as_num(argv[0]))) : num_val(0); }
static Val bi_math_min(int argc, Val *argv)   { if (argc < 2) return num_val(0); double a = as_num(argv[0]), b = as_num(argv[1]); return num_val(a < b ? a : b); }
static Val bi_math_max(int argc, Val *argv)   { if (argc < 2) return num_val(0); double a = as_num(argv[0]), b = as_num(argv[1]); return num_val(a > b ? a : b); }
static Val bi_math_clamp(int argc, Val *argv) {
    if (argc < 3) return num_val(0);
    double v = as_num(argv[0]), lo = as_num(argv[1]), hi = as_num(argv[2]);
    return num_val(v < lo ? lo : (v > hi ? hi : v));
}
static Val bi_math_random(int argc, Val *argv) {
    (void)argc; (void)argv;
    uint64_t r = 0;
    nx_csprng((uint8_t *)&r, sizeof(r));
    return num_val((double)(r >> 11) * (1.0 / 9007199254740992.0));
}

/* Native Zero-Dependency LZSS Binary Compression (`compress_bytes`, `decompress_bytes`, `compress_str`, `decompress_str`) */
static ObjBytes *lzss_compress_raw(const uint8_t *in, size_t len) {
    size_t cap = 8 + len + (len / 8) + 32;
    uint8_t *tmp = (uint8_t *)malloc(cap);
    tmp[0] = 'N'; tmp[1] = 'X'; tmp[2] = 'L'; tmp[3] = 'Z';
    uint32_t ulen = (uint32_t)len;
    tmp[4] = (uint8_t)(ulen & 0xFF); tmp[5] = (uint8_t)((ulen >> 8) & 0xFF);
    tmp[6] = (uint8_t)((ulen >> 16) & 0xFF); tmp[7] = (uint8_t)((ulen >> 24) & 0xFF);
    size_t op = 8, ip = 0;
    while (ip < len) {
        size_t fpos = op++;
        tmp[fpos] = 0;
        for (int bit = 0; bit < 8 && ip < len; bit++) {
            size_t best_len = 0, best_dist = 0;
            if (ip + 3 <= len) {
                size_t wstart = (ip > 1024) ? (ip - 1024) : 0;
                size_t max_m = len - ip;
                if (max_m > 18) max_m = 18;
                for (size_t j = ip; j > wstart; j--) {
                    size_t pos = j - 1;
                    if (in[pos] != in[ip] || in[pos + 1] != in[ip + 1] || in[pos + 2] != in[ip + 2]) continue;
                    size_t ml = 3;
                    while (ml < max_m && in[pos + ml] == in[ip + ml]) ml++;
                    if (ml > best_len) {
                        best_len = ml;
                        best_dist = ip - pos;
                        if (ml == max_m) break;
                    }
                }
            }
            if (best_len >= 3) {
                tmp[fpos] |= (uint8_t)(1U << bit);
                uint16_t tok = (uint16_t)(((best_dist & 0x0FFFU) << 4) | ((best_len - 3) & 0x0FU));
                tmp[op++] = (uint8_t)(tok & 0xFF);
                tmp[op++] = (uint8_t)(tok >> 8);
                ip += best_len;
            } else {
                tmp[op++] = in[ip++];
            }
        }
    }
    ObjBytes *out = new_bytes(op);
    memcpy(out->data, tmp, op);
    free(tmp);
    return out;
}

static ObjBytes *lzss_decompress_raw(const uint8_t *in, size_t in_len) {
    if (in_len < 8 || memcmp(in, "NXLZ", 4) != 0) return NULL;
    uint32_t orig_len = u32_le(in + 4);
    if (orig_len > 64U * 1024U * 1024U) return NULL;
    ObjBytes *out = new_bytes(orig_len);
    size_t ip = 8, op = 0;
    while (op < orig_len && ip < in_len) {
        uint8_t flags = in[ip++];
        for (int bit = 0; bit < 8 && op < orig_len; bit++) {
            if ((flags >> bit) & 1) {
                if (ip + 2 > in_len) return NULL;
                uint16_t tok = (uint16_t)(in[ip] | ((uint16_t)in[ip + 1] << 8));
                ip += 2;
                size_t dist = tok >> 4;
                size_t mlen = (size_t)(tok & 0x0F) + 3;
                if (dist == 0 || dist > op || op + mlen > orig_len) return NULL;
                for (size_t k = 0; k < mlen; k++) {
                    out->data[op] = out->data[op - dist];
                    op++;
                }
            } else {
                if (ip >= in_len) return NULL;
                out->data[op++] = in[ip++];
            }
        }
    }
    if (op != orig_len) return NULL;
    return out;
}

static Val bi_compress_bytes(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(new_bytes(0));
    if (IS_KIND(argv[0], OBJ_BYTES)) {
        ObjBytes *b = AS_BYTES(argv[0]);
        return OBJ_VAL(lzss_compress_raw(b->data, b->len));
    }
    ObjStr *s = val_to_str(argv[0]);
    return OBJ_VAL(lzss_compress_raw((const uint8_t *)s->chars, s->len));
}
static Val bi_decompress_bytes(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_BYTES)) return VAL_NIL;
    ObjBytes *b = AS_BYTES(argv[0]);
    ObjBytes *out = lzss_decompress_raw(b->data, b->len);
    return out ? OBJ_VAL(out) : VAL_NIL;
}
static Val bi_compress_str(int argc, Val *argv) {
    Val cb = bi_compress_bytes(argc, argv);
    if (!IS_KIND(cb, OBJ_BYTES)) return OBJ_VAL(cstr(""));
    ObjBytes *b = AS_BYTES(cb);
    return OBJ_VAL(b64url_enc_raw(b->data, b->len));
}
static Val bi_decompress_str(int argc, Val *argv) {
    if (argc < 1) return VAL_NIL;
    ObjStr *s = val_to_str(argv[0]);
    size_t pad = (4 - (s->len % 4)) % 4;
    char *std_b64 = (char *)malloc(s->len + pad + 1);
    for (size_t i = 0; i < s->len; i++) {
        char c = s->chars[i];
        std_b64[i] = (c == '-') ? '+' : (c == '_') ? '/' : c;
    }
    for (size_t i = 0; i < pad; i++) std_b64[s->len + i] = '=';
    std_b64[s->len + pad] = '\0';
    vm.gc_lock++;
    Val b64arg = OBJ_VAL(new_str(std_b64, s->len + pad));
    free(std_b64);
    Val dec = bi_b64_dec(1, &b64arg);
    ObjStr *raw = AS_STR(dec);
    ObjBytes *out = lzss_decompress_raw((const uint8_t *)raw->chars, raw->len);
    Val res = out ? OBJ_VAL(new_str((const char *)out->data, out->len)) : VAL_NIL;
    vm.gc_lock--;
    return res;
}

/* Functional Collections (`list_reduce`, `list_find`, `list_reverse`, `map_values`, `map_merge`) */
static Val bi_list_reduce(int argc, Val *argv) {
    if (argc < 3 || !IS_KIND(argv[0], OBJ_LIST)) return argc >= 3 ? argv[2] : VAL_NIL;
    ObjList *l = AS_LIST(argv[0]);
    Val acc = argv[2];
    *vm.sp++ = acc;
    for (size_t i = 0; i < l->len; i++) {
        Val args[2] = { vm.sp[-1], l->items[i] };
        Val res = VAL_NIL;
        vm_call_sync(argv[1], 2, args, &res);
        vm.sp[-1] = res;
    }
    acc = *(--vm.sp);
    return acc;
}
static Val bi_list_find(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_LIST)) return VAL_NIL;
    ObjList *l = AS_LIST(argv[0]);
    for (size_t i = 0; i < l->len; i++) {
        Val res = VAL_NIL, item = l->items[i];
        vm_call_sync(argv[1], 1, &item, &res);
        if (is_truthy(res)) return item;
    }
    return VAL_NIL;
}
static Val bi_list_reverse(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_LIST)) return VAL_NIL;
    ObjList *l = AS_LIST(argv[0]);
    for (size_t i = 0; i < l->len / 2; i++) {
        Val t = l->items[i];
        l->items[i] = l->items[l->len - 1 - i];
        l->items[l->len - 1 - i] = t;
    }
    return argv[0];
}
static Val bi_map_values(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(new_list(4));
    ObjMap *m = IS_KIND(argv[0], OBJ_MAP) ? AS_MAP(argv[0]) : (IS_KIND(argv[0], OBJ_INST) ? AS_INST(argv[0])->fields : NULL);
    if (!m) return OBJ_VAL(new_list(4));
    vm.gc_lock++;
    ObjList *out = new_list(m->len);
    for (size_t i = 0; i < m->cap; i++) {
        if (m->keys[i]) list_push(out, m->vals[i]);
    }
    vm.gc_lock--;
    return OBJ_VAL(out);
}
static Val bi_map_merge(int argc, Val *argv) {
    vm.gc_lock++;
    ObjMap *out = new_map();
    for (int a = 0; a < argc; a++) {
        if (!IS_KIND(argv[a], OBJ_MAP)) continue;
        ObjMap *m = AS_MAP(argv[a]);
        for (size_t i = 0; i < m->cap; i++) {
            if (m->keys[i]) map_set(out, m->keys[i], m->vals[i]);
        }
    }
    vm.gc_lock--;
    return OBJ_VAL(out);
}

static char g_main_base_dir[600] = "";

/* Full RFC-3629 UTF-8 Unicode Stdlib (`utf8_len`, `utf8_chars`, `utf8_at`, `utf8_slice`, `utf8_valid`) */
static size_t utf8_step(const uint8_t *s, size_t len, size_t pos, bool *valid_out) {
    if (pos >= len) return 0;
    uint8_t c0 = s[pos];
    if (c0 < 0x80) { if (valid_out) *valid_out = true; return 1; }
    if ((c0 & 0xE0) == 0xC0) {
        if (pos + 1 < len && (s[pos+1] & 0xC0) == 0x80) {
            uint32_t cp = ((uint32_t)(c0 & 0x1F) << 6) | (s[pos+1] & 0x3F);
            if (cp >= 0x80) { if (valid_out) *valid_out = true; return 2; }
        }
        if (valid_out) *valid_out = false;
        return 1;
    }
    if ((c0 & 0xF0) == 0xE0) {
        if (pos + 2 < len && (s[pos+1] & 0xC0) == 0x80 && (s[pos+2] & 0xC0) == 0x80) {
            uint32_t cp = ((uint32_t)(c0 & 0x0F) << 12) | ((uint32_t)(s[pos+1] & 0x3F) << 6) | (s[pos+2] & 0x3F);
            if (cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF)) { if (valid_out) *valid_out = true; return 3; }
        }
        if (valid_out) *valid_out = false;
        return 1;
    }
    if ((c0 & 0xF8) == 0xF0) {
        if (pos + 3 < len && (s[pos+1] & 0xC0) == 0x80 && (s[pos+2] & 0xC0) == 0x80 && (s[pos+3] & 0xC0) == 0x80) {
            uint32_t cp = ((uint32_t)(c0 & 0x07) << 18) | ((uint32_t)(s[pos+1] & 0x3F) << 12) |
                          ((uint32_t)(s[pos+2] & 0x3F) << 6) | (s[pos+3] & 0x3F);
            if (cp >= 0x10000 && cp <= 0x10FFFF) { if (valid_out) *valid_out = true; return 4; }
        }
        if (valid_out) *valid_out = false;
        return 1;
    }
    if (valid_out) *valid_out = false;
    return 1;
}

static Val bi_utf8_valid(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    if (IS_KIND(argv[0], OBJ_BYTES)) {
        ObjBytes *b = AS_BYTES(argv[0]);
        size_t i = 0;
        while (i < b->len) {
            bool ok = false;
            size_t st = utf8_step(b->data, b->len, i, &ok);
            if (!ok || st == 0) return VAL_FALSE;
            i += st;
        }
        return VAL_TRUE;
    }
    ObjStr *s = val_to_str(argv[0]);
    size_t i = 0;
    while (i < s->len) {
        bool ok = false;
        size_t st = utf8_step((const uint8_t *)s->chars, s->len, i, &ok);
        if (!ok || st == 0) return VAL_FALSE;
        i += st;
    }
    return VAL_TRUE;
}

static Val bi_utf8_len(int argc, Val *argv) {
    if (argc < 1) return num_val(0);
    ObjStr *s = val_to_str(argv[0]);
    size_t i = 0, cnt = 0;
    while (i < s->len) {
        size_t st = utf8_step((const uint8_t *)s->chars, s->len, i, NULL);
        i += st ? st : 1;
        cnt++;
    }
    return num_val((double)cnt);
}

static Val bi_utf8_chars(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(new_list(4));
    ObjStr *s = val_to_str(argv[0]);
    vm.gc_lock++;
    ObjList *out = new_list(s->len < 16 ? s->len : 16);
    size_t i = 0;
    while (i < s->len) {
        size_t st = utf8_step((const uint8_t *)s->chars, s->len, i, NULL);
        if (st == 0) st = 1;
        list_push(out, OBJ_VAL(new_str(s->chars + i, st)));
        i += st;
    }
    vm.gc_lock--;
    return OBJ_VAL(out);
}

static Val bi_utf8_at(int argc, Val *argv) {
    if (argc < 2) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]);
    int64_t idx = (int64_t)as_num(argv[1]);
    size_t total = (size_t)as_num(bi_utf8_len(1, argv));
    if (idx < 0) idx += (int64_t)total;
    if (idx < 0 || (size_t)idx >= total) return OBJ_VAL(cstr(""));
    size_t i = 0, cur = 0;
    while (i < s->len) {
        size_t st = utf8_step((const uint8_t *)s->chars, s->len, i, NULL);
        if (st == 0) st = 1;
        if (cur == (size_t)idx) return OBJ_VAL(new_str(s->chars + i, st));
        i += st; cur++;
    }
    return OBJ_VAL(cstr(""));
}

static Val bi_utf8_slice(int argc, Val *argv) {
    if (argc < 3) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]);
    size_t total = (size_t)as_num(bi_utf8_len(1, argv));
    int64_t a = (int64_t)as_num(argv[1]), b = (int64_t)as_num(argv[2]);
    if (a < 0) a += (int64_t)total;
    if (b < 0) b += (int64_t)total;
    if (a < 0) a = 0;
    if ((size_t)a > total) a = (int64_t)total;
    if (b < a) b = a;
    if ((size_t)b > total) b = (int64_t)total;
    size_t i = 0, cur = 0, b_start = s->len, b_end = s->len;
    while (i <= s->len) {
        if (cur == (size_t)a) b_start = i;
        if (cur == (size_t)b) { b_end = i; break; }
        if (i >= s->len) break;
        size_t st = utf8_step((const uint8_t *)s->chars, s->len, i, NULL);
        i += st ? st : 1; cur++;
    }
    return OBJ_VAL(new_str(s->chars + b_start, b_end >= b_start ? (b_end - b_start) : 0));
}

/* ==================== STAGE 3: NON-BLOCKING EVENT-LOOP HTTP/1.1 + RAW TCP + CRASH-SAFE CRC-32 WAL ==================== */
static void nx_set_nonblock(nx_sock_t s) {
#ifdef _WIN32
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
#else
    int fl = fcntl(s, F_GETFL, 0);
    if (fl >= 0) fcntl(s, F_SETFL, fl | O_NONBLOCK);
#endif
}
static bool nx_sock_wouldblock(void) {
#ifdef _WIN32
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS;
#endif
}

/* Raw TCP Client Sockets (`tcp_connect`, `tcp_send`, `tcp_recv`, `tcp_close`) */
#define NX_MAX_TCP 64
static nx_sock_t g_tcp_socks[NX_MAX_TCP];
static bool g_tcp_used[NX_MAX_TCP];

static Val bi_tcp_connect(int argc, Val *argv) {
    if (argc < 2) return num_val(-1);
    ObjStr *host = val_to_str(argv[0]);
    int port = (int)as_num(argv[1]);
    nx_net_init();
    nx_unlock(&g_vm_lock);
    nx_sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == NX_BAD_SOCK) { nx_lock(&g_vm_lock); return num_val(-1); }
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = (uint32_t)inet_addr(host->chars);
    if (sa.sin_addr.s_addr == INADDR_NONE) {
        struct hostent *he = gethostbyname(host->chars);
        if (!he) { nx_close_sock(s); nx_lock(&g_vm_lock); return num_val(-1); }
        memcpy(&sa.sin_addr, he->h_addr_list[0], (size_t)he->h_length);
    }
    if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        nx_close_sock(s); nx_lock(&g_vm_lock); return num_val(-1);
    }
    nx_lock(&g_vm_lock);
    for (int i = 1; i < NX_MAX_TCP; i++) {
        if (!g_tcp_used[i]) { g_tcp_used[i] = true; g_tcp_socks[i] = s; return num_val((double)i); }
    }
    nx_close_sock(s);
    return num_val(-1);
}
static Val bi_tcp_send(int argc, Val *argv) {
    if (argc < 2) return num_val(-1);
    int h = (int)as_num(argv[0]);
    if (h <= 0 || h >= NX_MAX_TCP || !g_tcp_used[h]) return num_val(-1);
    ObjStr *s = val_to_str(argv[1]);
    char *copy = nx_strdup(s->chars);
    size_t len = s->len;
    nx_sock_t fd = g_tcp_socks[h];
    nx_unlock(&g_vm_lock);
    int sent = (int)send(fd, copy, (int)len, 0);
    nx_lock(&g_vm_lock);
    free(copy);
    return num_val((double)sent);
}
static Val bi_tcp_recv(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr(""));
    int h = (int)as_num(argv[0]);
    int maxb = (argc >= 2 && as_num(argv[1]) > 0) ? (int)as_num(argv[1]) : 4096;
    if (maxb > 1048576) maxb = 1048576;
    if (h <= 0 || h >= NX_MAX_TCP || !g_tcp_used[h]) return OBJ_VAL(cstr(""));
    char *buf = (char *)malloc((size_t)maxb + 1);
    nx_sock_t fd = g_tcp_socks[h];
    nx_unlock(&g_vm_lock);
    int n = (int)recv(fd, buf, maxb, 0);
    nx_lock(&g_vm_lock);
    if (n <= 0) { free(buf); return OBJ_VAL(cstr("")); }
    buf[n] = '\0';
    ObjStr *r = new_str(buf, (size_t)n);
    free(buf);
    return OBJ_VAL(r);
}
static Val bi_tcp_close(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    int h = (int)as_num(argv[0]);
    if (h <= 0 || h >= NX_MAX_TCP || !g_tcp_used[h]) return VAL_FALSE;
    nx_close_sock(g_tcp_socks[h]);
    g_tcp_used[h] = false;
    return VAL_TRUE;
}

/* Non-Blocking Multiplexed Event-Loop HTTP/1.1 Server (`http_serve_async(port, max_reqs, handler)`) */
#define EV_MAX_CONNS 256
#define EV_MAX_HDR_BYTES 16384
#define EV_MAX_BODY_BYTES 1048576
#define EV_IDLE_TIMEOUT_MS 15000.0
enum { EV_FREE = 0, EV_READ = 1, EV_WRITE = 2 };
typedef struct {
    int state;
    nx_sock_t fd;
    char *rbuf;
    size_t rlen, rcap;
    char *wbuf;
    size_t wlen, wsent;
    bool keep_alive;
    double last_ms;
} EvConn;

static const char *ev_status_text(int code) {
    switch (code) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 413: return "Payload Too Large";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        default:  return "OK";
    }
}

static void ev_close_conn(EvConn *c) {
    if (c->state != EV_FREE) {
        nx_close_sock(c->fd);
        free(c->rbuf); c->rbuf = NULL; c->rlen = c->rcap = 0;
        free(c->wbuf); c->wbuf = NULL; c->wlen = c->wsent = 0;
        c->state = EV_FREE;
    }
}

static void ev_queue_error(EvConn *c, int code, const char *msg) {
    size_t mlen = strlen(msg);
    char hdr[256];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
        code, ev_status_text(code), mlen);
    c->wlen = (size_t)hlen + mlen;
    c->wbuf = (char *)malloc(c->wlen + 1);
    memcpy(c->wbuf, hdr, (size_t)hlen);
    memcpy(c->wbuf + hlen, msg, mlen);
    c->wsent = 0;
    c->keep_alive = false;
    c->state = EV_WRITE;
}

/* Returns: 1=complete, 0=need more bytes, -400=bad request, -413=payload/header too large */
static int ev_req_status(const char *buf, size_t len, size_t *hdr_end_out, size_t *body_len_out) {
    const char *eoh = strstr(buf, "\r\n\r\n");
    if (!eoh) {
        if (len > EV_MAX_HDR_BYTES) return -413;
        return 0;
    }
    size_t hend = (size_t)(eoh - buf) + 4;
    if (hend > EV_MAX_HDR_BYTES) return -413;
    size_t clen = 0;
    const char *p = buf;
    while (p < eoh) {
        const char *nl = strstr(p, "\r\n");
        if (!nl || nl > eoh) break;
        if ((size_t)(nl - p) > 15 &&
            (strncasecmp(p, "Content-Length:", 15) == 0)) {
            const char *vp = p + 15;
            while (vp < nl && (*vp == ' ' || *vp == '\t')) vp++;
            if (vp >= nl || !isdigit((unsigned char)*vp)) return -400;
            unsigned long long v = strtoull(vp, NULL, 10);
            if (v > EV_MAX_BODY_BYTES) return -413;
            clen = (size_t)v;
        }
        p = nl + 2;
    }
    if (len < hend + clen) return 0;
    *hdr_end_out = hend;
    *body_len_out = clen;
    return 1;
}

static ObjMap *ev_parse_headers(const char *buf, size_t hend) {
    ObjMap *hm = new_map();
    const char *first_nl = strstr(buf, "\r\n");
    if (!first_nl) return hm;
    const char *p = first_nl + 2;
    const char *end = buf + (hend >= 4 ? hend - 4 : hend);
    while (p < end) {
        const char *nl = strstr(p, "\r\n");
        if (!nl || nl > end) nl = end;
        const char *col = (const char *)memchr(p, ':', (size_t)(nl - p));
        if (col && col > p) {
            size_t klen = (size_t)(col - p);
            if (klen > 120) klen = 120;
            char kbuf[128];
            for (size_t i = 0; i < klen; i++) kbuf[i] = (char)tolower((unsigned char)p[i]);
            kbuf[klen] = '\0';
            const char *vs = col + 1;
            while (vs < nl && (*vs == ' ' || *vs == '\t')) vs++;
            size_t vlen = (size_t)(nl - vs);
            if (vlen > 2048) vlen = 2048;
            map_set(hm, cstr(kbuf), OBJ_VAL(new_str(vs, vlen)));
        }
        if (nl >= end) break;
        p = nl + 2;
    }
    return hm;
}

static Val bi_http_serve_async(int argc, Val *argv) {
    if (argc < 3) return num_val(-1);
    int port = (int)as_num(argv[0]), max_reqs = (int)as_num(argv[1]);
    Val handler = argv[2];
    if (IS_KIND(handler, OBJ_STR)) {
        Val fn = VAL_NIL;
        if (!map_get(vm.globals, AS_STR(handler), &fn)) return num_val(-4);
        handler = fn;
    }
    nx_net_init();
    nx_sock_t srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == NX_BAD_SOCK) return num_val(-1);
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
    nx_set_nonblock(srv);
    struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port); sa.sin_addr.s_addr = INADDR_ANY;
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(srv, 128) != 0) {
        nx_close_sock(srv);
        return num_val(-2);
    }

    EvConn *conns = (EvConn *)calloc(EV_MAX_CONNS, sizeof(EvConn));
    Val *hroot = vm.sp;
    *vm.sp++ = handler;
    int handled = 0;

    while (true) {
        int active_writers = 0;
        double now_ms = (double)nx_tick_ms();
        for (int i = 0; i < EV_MAX_CONNS; i++) {
            if (conns[i].state != EV_FREE && (now_ms - conns[i].last_ms) > EV_IDLE_TIMEOUT_MS) {
                ev_close_conn(&conns[i]);
            }
            if (conns[i].state == EV_WRITE) active_writers++;
        }
        if (max_reqs > 0 && handled >= max_reqs && active_writers == 0) break;

        fd_set rfds, wfds;
        FD_ZERO(&rfds); FD_ZERO(&wfds);
        int nfds = 0;
        if (max_reqs <= 0 || handled < max_reqs) {
            FD_SET(srv, &rfds);
#ifndef _WIN32
            if ((int)srv + 1 > nfds) nfds = (int)srv + 1;
#endif
        }
        for (int i = 0; i < EV_MAX_CONNS; i++) {
            if (conns[i].state == EV_READ) {
                FD_SET(conns[i].fd, &rfds);
#ifndef _WIN32
                if ((int)conns[i].fd + 1 > nfds) nfds = (int)conns[i].fd + 1;
#endif
            } else if (conns[i].state == EV_WRITE) {
                FD_SET(conns[i].fd, &wfds);
#ifndef _WIN32
                if ((int)conns[i].fd + 1 > nfds) nfds = (int)conns[i].fd + 1;
#endif
            }
        }

        struct timeval tv; tv.tv_sec = 0; tv.tv_usec = 50000;
        nx_unlock(&g_vm_lock);
        int ready = select(nfds, &rfds, &wfds, NULL, &tv);
        nx_lock(&g_vm_lock);
        if (ready < 0) break;
        if (ready == 0) continue;

        now_ms = (double)nx_tick_ms();
        if (FD_ISSET(srv, &rfds)) {
            for (int a = 0; a < 64; a++) {
                nx_sock_t cli = accept(srv, NULL, NULL);
                if (cli == NX_BAD_SOCK) break;
                int slot = -1;
                for (int i = 0; i < EV_MAX_CONNS; i++) { if (conns[i].state == EV_FREE) { slot = i; break; } }
                if (slot < 0) { nx_close_sock(cli); continue; }
                nx_set_nonblock(cli);
                conns[slot].state = EV_READ;
                conns[slot].fd = cli;
                conns[slot].rcap = 4096;
                conns[slot].rbuf = (char *)malloc(conns[slot].rcap);
                conns[slot].rlen = 0;
                conns[slot].rbuf[0] = '\0';
                conns[slot].last_ms = now_ms;
            }
        }

        for (int i = 0; i < EV_MAX_CONNS; i++) {
            EvConn *c = &conns[i];
            if (c->state == EV_READ && FD_ISSET(c->fd, &rfds)) {
                if (c->rlen + 2048 >= c->rcap) {
                    if (c->rcap >= EV_MAX_BODY_BYTES + EV_MAX_HDR_BYTES) {
                        ev_queue_error(c, 413, "Payload Too Large");
                        continue;
                    }
                    c->rcap *= 2;
                    c->rbuf = (char *)realloc(c->rbuf, c->rcap);
                }
                int n = (int)recv(c->fd, c->rbuf + c->rlen, (int)(c->rcap - c->rlen - 1), 0);
                if (n < 0) { if (!nx_sock_wouldblock()) ev_close_conn(c); continue; }
                if (n == 0) { ev_close_conn(c); continue; }
                c->rlen += (size_t)n;
                c->rbuf[c->rlen] = '\0';
                c->last_ms = now_ms;

                size_t hend = 0, blen = 0;
                int rst = ev_req_status(c->rbuf, c->rlen, &hend, &blen);
                if (rst < 0) {
                    ev_queue_error(c, -rst, rst == -413 ? "Payload Too Large" : "Bad Request");
                    continue;
                }
                if (rst == 1) {
                    char method[16] = "", full_path[1024] = "";
                    if (sscanf(c->rbuf, "%15s %1023s", method, full_path) != 2 || full_path[0] != '/') {
                        ev_queue_error(c, 400, "Bad Request");
                        continue;
                    }
                    char *qmark = strchr(full_path, '?');
                    char query_str[512] = "";
                    if (qmark) { snprintf(query_str, sizeof(query_str), "%s", qmark + 1); *qmark = '\0'; }

                    vm.gc_lock++;
                    ObjMap *hdrs = ev_parse_headers(c->rbuf, hend);
                    Val conn_v = VAL_NIL;
                    bool client_close = (map_get(hdrs, cstr("connection"), &conn_v) &&
                                         IS_KIND(conn_v, OBJ_STR) &&
                                         strncasecmp(AS_STR(conn_v)->chars, "close", 5) == 0);
                    c->keep_alive = (!client_close && (max_reqs <= 0 || handled + 1 < max_reqs));

                    ObjMap *req = new_map();
                    map_set(req, cstr("method"), OBJ_VAL(cstr(method)));
                    map_set(req, cstr("path"), OBJ_VAL(cstr(full_path)));
                    map_set(req, cstr("query"), OBJ_VAL(cstr(query_str)));
                    map_set(req, cstr("headers"), OBJ_VAL(hdrs));
                    map_set(req, cstr("body"), OBJ_VAL(new_str(c->rbuf + hend, blen)));
                    Val rarg = OBJ_VAL(req), out = VAL_NIL;
                    vm.gc_lock--;

                    *vm.sp++ = rarg;
                    vm_call_sync(handler, 1, &rarg, &out);
                    vm.sp--;

                    int status = 200;
                    const char *ctype = "text/plain; charset=utf-8";
                    ObjStr *body_s = NULL;
                    ObjMap *out_hdrs = NULL;
                    if (IS_KIND(out, OBJ_MAP)) {
                        ObjMap *rm = AS_MAP(out);
                        Val sv = VAL_NIL, tv = VAL_NIL, bv = VAL_NIL, hv = VAL_NIL;
                        if (map_get(rm, cstr("status"), &sv) && IS_NUM(sv)) status = (int)as_num(sv);
                        if (map_get(rm, cstr("type"), &tv) && IS_KIND(tv, OBJ_STR)) ctype = AS_STR(tv)->chars;
                        if (map_get(rm, cstr("headers"), &hv) && IS_KIND(hv, OBJ_MAP)) out_hdrs = AS_MAP(hv);
                        if (map_get(rm, cstr("body"), &bv)) body_s = val_to_str(bv);
                        else body_s = cstr("");
                    } else {
                        body_s = val_to_str(out);
                        if (body_s->len > 0 && (body_s->chars[0] == '{' || body_s->chars[0] == '['))
                            ctype = "application/json; charset=utf-8";
                    }

                    const char *conn_hdr = c->keep_alive ? "keep-alive" : "close";
                    SB hsb; sb_init(&hsb, 512);
                    char top[512];
                    int tlen = snprintf(top, sizeof(top),
                        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: %s\r\nX-Powered-By: NEXUS-1.0-EventLoop\r\n",
                        status, ev_status_text(status), ctype, body_s->len, conn_hdr);
                    sb_add(&hsb, top, (size_t)tlen);
                    if (out_hdrs) {
                        for (size_t hi = 0; hi < out_hdrs->cap; hi++) {
                            if (!out_hdrs->keys[hi]) continue;
                            ObjStr *hv_s = val_to_str(out_hdrs->vals[hi]);
                            sb_add(&hsb, out_hdrs->keys[hi]->chars, out_hdrs->keys[hi]->len);
                            sb_cstr(&hsb, ": ");
                            sb_add(&hsb, hv_s->chars, hv_s->len);
                            sb_cstr(&hsb, "\r\n");
                        }
                    }
                    sb_cstr(&hsb, "\r\n");
                    c->wlen = hsb.len + body_s->len;
                    c->wbuf = (char *)malloc(c->wlen + 1);
                    memcpy(c->wbuf, hsb.buf, hsb.len);
                    if (body_s->len) memcpy(c->wbuf + hsb.len, body_s->chars, body_s->len);
                    free(hsb.buf);
                    c->wsent = 0;
                    c->state = EV_WRITE;
                    handled++;
                }
            }
            if (c->state == EV_WRITE && FD_ISSET(c->fd, &wfds)) {
                int n = (int)send(c->fd, c->wbuf + c->wsent, (int)(c->wlen - c->wsent), 0);
                if (n < 0) { if (!nx_sock_wouldblock()) ev_close_conn(c); continue; }
                c->wsent += (size_t)n;
                c->last_ms = now_ms;
                if (c->wsent >= c->wlen) {
                    free(c->wbuf); c->wbuf = NULL; c->wlen = c->wsent = 0;
                    if (c->keep_alive && (max_reqs <= 0 || handled < max_reqs)) {
                        c->rlen = 0; c->rbuf[0] = '\0'; c->state = EV_READ;
                    } else {
                        ev_close_conn(c);
                    }
                }
            }
        }
    }

    for (int i = 0; i < EV_MAX_CONNS; i++) ev_close_conn(&conns[i]);
    free(conns);
    vm.sp = hroot;
    nx_close_sock(srv);
    return num_val((double)handled);
}
/* Crash-Safe CRC-32 Write-Ahead Log (WAL) ACID Storage Engine (`wal_*`) */
static uint32_t nx_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
    }
    return ~crc;
}

#ifdef _WIN32
static volatile LONG g_wal_spin = 0;
static void wal_lock(void)   { while (InterlockedCompareExchange(&g_wal_spin, 1, 0) != 0) SwitchToThread(); }
static void wal_unlock(void) { InterlockedExchange(&g_wal_spin, 0); }
#else
static pthread_mutex_t g_wal_mtx = PTHREAD_MUTEX_INITIALIZER;
static void wal_lock(void)   { pthread_mutex_lock(&g_wal_mtx); }
static void wal_unlock(void) { pthread_mutex_unlock(&g_wal_mtx); }
#endif

static void wal_fsync(FILE *f) {
    if (!f) return;
    fflush(f);
#ifdef _WIN32
    _commit(_fileno(f));
#else
    fsync(fileno(f));
#endif
}

typedef struct {
    uint8_t op; /* 1=SET, 2=DEL */
    char *key;
    char *val_json;
} WalOp;

typedef struct {
    bool open;
    char base_path[512];
    char snap_path[528];
    char wal_path[528];
    FILE *wal_fp;
    ObjMap *store; /* rooted directly by wal_mark_roots() during GC */
    bool in_tx;
    WalOp *tx_ops;
    size_t tx_len, tx_cap;
    uint64_t replayed_frames;
    uint64_t torn_frames;
    uint64_t commits;
} NxWal;

#define NX_MAX_WALS 32
static NxWal g_wals[NX_MAX_WALS];

static void wal_mark_roots(void) {
    for (int i = 1; i < NX_MAX_WALS; i++) {
        if (g_wals[i].open && g_wals[i].store) {
            mark_obj((Obj *)g_wals[i].store);
        }
    }
}

static ObjMap *wal_get_store(NxWal *w) {
    if (!w->store) w->store = new_map();
    return w->store;
}

static void wal_put_u32(uint8_t *p, uint32_t v) {
    p[0]=(uint8_t)(v&0xFF); p[1]=(uint8_t)((v>>8)&0xFF); p[2]=(uint8_t)((v>>16)&0xFF); p[3]=(uint8_t)((v>>24)&0xFF);
}

static bool wal_append_frame(FILE *fp, uint8_t op, const char *k, size_t klen, const char *v, size_t vlen) {
    if (!fp) return false;
    size_t pay_len = 1 + 4 + 4 + klen + vlen;
    uint8_t *pay = (uint8_t *)malloc(pay_len);
    pay[0] = op;
    wal_put_u32(pay + 1, (uint32_t)klen);
    wal_put_u32(pay + 5, (uint32_t)vlen);
    if (klen) memcpy(pay + 9, k, klen);
    if (vlen) memcpy(pay + 9 + klen, v, vlen);
    uint32_t crc = nx_crc32(pay, pay_len);
    uint8_t hdr[12];
    memcpy(hdr, "NXWL", 4);
    wal_put_u32(hdr + 4, (uint32_t)pay_len);
    wal_put_u32(hdr + 8, crc);
    bool ok = (fwrite(hdr, 1, 12, fp) == 12 && fwrite(pay, 1, pay_len, fp) == pay_len);
    free(pay);
    return ok;
}

static void wal_clear_tx(NxWal *w) {
    for (size_t i = 0; i < w->tx_len; i++) { free(w->tx_ops[i].key); free(w->tx_ops[i].val_json); }
    free(w->tx_ops); w->tx_ops = NULL; w->tx_len = w->tx_cap = 0;
    w->in_tx = false;
}

static Val bi_wal_open(int argc, Val *argv) {
    if (argc < 1) return num_val(-1);
    int hid = -1;
    for (int i = 1; i < NX_MAX_WALS; i++) { if (!g_wals[i].open) { hid = i; break; } }
    if (hid < 0) return num_val(-1);

    NxWal *w = &g_wals[hid];
    memset(w, 0, sizeof(*w));
    ObjStr *bp = val_to_str(argv[0]);
    snprintf(w->base_path, sizeof(w->base_path), "%s", bp->chars);
    snprintf(w->snap_path, sizeof(w->snap_path), "%s.snap", bp->chars);
    snprintf(w->wal_path, sizeof(w->wal_path), "%s.wal", bp->chars);

    vm.gc_lock++;
    ObjMap *store = new_map();
    w->store = store;

    /* 1. Load base snapshot if present */
    size_t sn = 0;
    char *sb = read_all_file(w->snap_path, &sn);
    if (sb) {
        const char *jp = sb;
        Val pv = jval(&jp);
        if (IS_KIND(pv, OBJ_MAP)) {
            ObjMap *pm = AS_MAP(pv);
            for (size_t i = 0; i < pm->cap; i++) {
                if (pm->keys[i]) map_set(store, pm->keys[i], pm->vals[i]);
            }
        }
        free(sb);
    }

    /* 2. Replay CRC-32 verified WAL frames & recover cleanly from any torn/corrupted tail */
    FILE *rf = fopen(w->wal_path, "rb");
    if (rf) {
        size_t valid_end = 0;
        while (true) {
            uint8_t hdr[12];
            size_t hr = fread(hdr, 1, 12, rf);
            if (hr == 0) break;
            if (hr < 12 || memcmp(hdr, "NXWL", 4) != 0) { w->torn_frames++; break; }
            uint32_t plen = u32_le(hdr + 4);
            uint32_t want_crc = u32_le(hdr + 8);
            if (plen < 9 || plen > 16U * 1024U * 1024U) { w->torn_frames++; break; }
            uint8_t *pay = (uint8_t *)malloc(plen);
            if (fread(pay, 1, plen, rf) != plen) { free(pay); w->torn_frames++; break; }
            if (nx_crc32(pay, plen) != want_crc) { free(pay); w->torn_frames++; break; }
            uint8_t op = pay[0];
            uint32_t klen = u32_le(pay + 1);
            uint32_t vlen = u32_le(pay + 5);
            if ((uint64_t)9 + klen + vlen != plen) { free(pay); w->torn_frames++; break; }
            ObjStr *ks = new_str((const char *)(pay + 9), klen);
            if (op == 1) {
                char *vj = (char *)malloc(vlen + 1);
                memcpy(vj, pay + 9 + klen, vlen); vj[vlen] = '\0';
                const char *jp = vj;
                map_set(store, ks, jval(&jp));
                free(vj);
            } else if (op == 2) {
                map_del(store, ks);
            }
            free(pay);
            valid_end += 12 + plen;
            w->replayed_frames++;
        }
        fclose(rf);
        /* Truncate any torn/corrupted trailing bytes cleanly so subsequent appends remain valid */
        if (w->torn_frames > 0) {
            FILE *tf = fopen(w->wal_path, "r+b");
            if (tf) {
#ifdef _WIN32
                _chsize_s(_fileno(tf), (__int64)valid_end);
#else
                if (ftruncate(fileno(tf), (off_t)valid_end) != 0) {}
#endif
                wal_fsync(tf);
                fclose(tf);
            }
        }
    }

    w->wal_fp = fopen(w->wal_path, "ab");
    w->open = (w->wal_fp != NULL);
    vm.gc_lock--;
    return w->open ? num_val((double)hid) : num_val(-1);
}

static Val bi_wal_set(int argc, Val *argv) {
    if (argc < 3) return VAL_FALSE;
    int hid = (int)as_num(argv[0]);
    if (hid <= 0 || hid >= NX_MAX_WALS || !g_wals[hid].open) return VAL_FALSE;
    NxWal *w = &g_wals[hid];
    vm.gc_lock++;
    ObjStr *ks = val_to_str(argv[1]);
    Val js = bi_json_stringify(1, &argv[2]);
    ObjStr *vs = AS_STR(js);
    bool ok = true;
    if (w->in_tx) {
        if (w->tx_len >= w->tx_cap) {
            w->tx_cap = w->tx_cap ? w->tx_cap * 2 : 16;
            w->tx_ops = (WalOp *)realloc(w->tx_ops, w->tx_cap * sizeof(WalOp));
        }
        w->tx_ops[w->tx_len++] = (WalOp){ 1, nx_strdup(ks->chars), nx_strdup(vs->chars) };
    } else {
        wal_lock();
        ok = wal_append_frame(w->wal_fp, 1, ks->chars, ks->len, vs->chars, vs->len);
        if (ok) { wal_fsync(w->wal_fp); map_set(wal_get_store(w), ks, argv[2]); w->commits++; }
        wal_unlock();
    }
    vm.gc_lock--;
    return BOOL_VAL(ok);
}

static Val bi_wal_del(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    int hid = (int)as_num(argv[0]);
    if (hid <= 0 || hid >= NX_MAX_WALS || !g_wals[hid].open) return VAL_FALSE;
    NxWal *w = &g_wals[hid];
    vm.gc_lock++;
    ObjStr *ks = val_to_str(argv[1]);
    bool ok = true;
    if (w->in_tx) {
        if (w->tx_len >= w->tx_cap) {
            w->tx_cap = w->tx_cap ? w->tx_cap * 2 : 16;
            w->tx_ops = (WalOp *)realloc(w->tx_ops, w->tx_cap * sizeof(WalOp));
        }
        w->tx_ops[w->tx_len++] = (WalOp){ 2, nx_strdup(ks->chars), nx_strdup("") };
    } else {
        wal_lock();
        ok = wal_append_frame(w->wal_fp, 2, ks->chars, ks->len, "", 0);
        if (ok) { wal_fsync(w->wal_fp); map_del(wal_get_store(w), ks); w->commits++; }
        wal_unlock();
    }
    vm.gc_lock--;
    return BOOL_VAL(ok);
}

static Val bi_wal_get(int argc, Val *argv) {
    if (argc < 2) return VAL_NIL;
    int hid = (int)as_num(argv[0]);
    if (hid <= 0 || hid >= NX_MAX_WALS || !g_wals[hid].open) return argc >= 3 ? argv[2] : VAL_NIL;
    NxWal *w = &g_wals[hid];
    vm.gc_lock++;
    ObjStr *ks = val_to_str(argv[1]);
    Val res = argc >= 3 ? argv[2] : VAL_NIL;
    bool handled = false;
    /* Read-your-own-writes inside active transaction */
    if (w->in_tx) {
        for (size_t i = w->tx_len; i > 0; i--) {
            if (strcmp(w->tx_ops[i - 1].key, ks->chars) == 0) {
                if (w->tx_ops[i - 1].op != 2) {
                    const char *jp = w->tx_ops[i - 1].val_json;
                    res = jval(&jp);
                }
                handled = true;
                break;
            }
        }
    }
    if (!handled) {
        Val out = VAL_NIL;
        if (map_get(wal_get_store(w), ks, &out)) res = out;
    }
    vm.gc_lock--;
    return res;
}

static Val bi_wal_begin(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    int hid = (int)as_num(argv[0]);
    if (hid <= 0 || hid >= NX_MAX_WALS || !g_wals[hid].open || g_wals[hid].in_tx) return VAL_FALSE;
    g_wals[hid].in_tx = true;
    return VAL_TRUE;
}

static Val bi_wal_rollback(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    int hid = (int)as_num(argv[0]);
    if (hid <= 0 || hid >= NX_MAX_WALS || !g_wals[hid].open) return VAL_FALSE;
    wal_clear_tx(&g_wals[hid]);
    return VAL_TRUE;
}

static Val bi_wal_commit(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    int hid = (int)as_num(argv[0]);
    if (hid <= 0 || hid >= NX_MAX_WALS || !g_wals[hid].open || !g_wals[hid].in_tx) return VAL_FALSE;
    NxWal *w = &g_wals[hid];
    vm.gc_lock++;
    ObjMap *store = wal_get_store(w);
    wal_lock();
    bool ok = true;
    for (size_t i = 0; i < w->tx_len; i++) {
        WalOp *op = &w->tx_ops[i];
        if (!wal_append_frame(w->wal_fp, op->op, op->key, strlen(op->key), op->val_json, strlen(op->val_json))) {
            ok = false; break;
        }
    }
    if (ok) {
        wal_fsync(w->wal_fp);
        for (size_t i = 0; i < w->tx_len; i++) {
            WalOp *op = &w->tx_ops[i];
            if (op->op == 1) { const char *jp = op->val_json; map_set(store, cstr(op->key), jval(&jp)); }
            else map_del(store, cstr(op->key));
        }
        w->commits++;
    }
    wal_unlock();
    wal_clear_tx(w);
    vm.gc_lock--;
    return BOOL_VAL(ok);
}

static Val bi_wal_checkpoint(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    int hid = (int)as_num(argv[0]);
    if (hid <= 0 || hid >= NX_MAX_WALS || !g_wals[hid].open) return VAL_FALSE;
    NxWal *w = &g_wals[hid];
    vm.gc_lock++;
    Val sv = OBJ_VAL(wal_get_store(w));
    Val js = bi_json_stringify(1, &sv);
    ObjStr *s = AS_STR(js);
    char tmp_path[544];
    snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", w->snap_path);
    FILE *tf = fopen(tmp_path, "wb");
    if (!tf) { vm.gc_lock--; return VAL_FALSE; }
    bool ok = (s->len == 0 || fwrite(s->chars, 1, s->len, tf) == s->len);
    wal_fsync(tf);
    fclose(tf);
    if (ok) {
#ifdef _WIN32
        ok = (MoveFileExA(tmp_path, w->snap_path, MOVEFILE_REPLACE_EXISTING) != 0);
#else
        ok = (rename(tmp_path, w->snap_path) == 0);
#endif
    }
    if (ok) {
        if (w->wal_fp) fclose(w->wal_fp);
        FILE *wf = fopen(w->wal_path, "wb");
        if (wf) { wal_fsync(wf); fclose(wf); }
        w->wal_fp = fopen(w->wal_path, "ab");
        ok = (w->wal_fp != NULL);
    }
    vm.gc_lock--;
    return BOOL_VAL(ok);
}

static Val bi_wal_stats(int argc, Val *argv) {
    if (argc < 1) return VAL_NIL;
    int hid = (int)as_num(argv[0]);
    if (hid <= 0 || hid >= NX_MAX_WALS || !g_wals[hid].open) return VAL_NIL;
    NxWal *w = &g_wals[hid];
    vm.gc_lock++;
    ObjMap *m = new_map();
    map_set(m, cstr("keys"), num_val((double)wal_get_store(w)->len));
    map_set(m, cstr("replayed"), num_val((double)w->replayed_frames));
    map_set(m, cstr("torn_recovered"), num_val((double)w->torn_frames));
    map_set(m, cstr("commits"), num_val((double)w->commits));
    vm.gc_lock--;
    return OBJ_VAL(m);
}

static Val bi_wal_close(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    int hid = (int)as_num(argv[0]);
    if (hid <= 0 || hid >= NX_MAX_WALS || !g_wals[hid].open) return VAL_FALSE;
    NxWal *w = &g_wals[hid];
    wal_clear_tx(w);
    if (w->wal_fp) { wal_fsync(w->wal_fp); fclose(w->wal_fp); w->wal_fp = NULL; }
    w->store = NULL;
    w->open = false;
    return VAL_TRUE;
}

/* ==================== STAGE 4: ARCH INFO + NATIVE INTERACTIVE WINDOW/FRAMEBUFFER + WEBGPU GENERATOR ==================== */
static Val bi_arch_info(int argc, Val *argv) {
    (void)argc; (void)argv;
    vm.gc_lock++;
    ObjMap *m = new_map();
#if defined(__x86_64__) || defined(_M_X64)
    map_set(m, cstr("arch"), OBJ_VAL(cstr("x86_64")));
#elif defined(__aarch64__) || defined(_M_ARM64)
    map_set(m, cstr("arch"), OBJ_VAL(cstr("aarch64")));
#else
    map_set(m, cstr("arch"), OBJ_VAL(cstr("generic")));
#endif
#if defined(_WIN32)
    map_set(m, cstr("os"), OBJ_VAL(cstr("windows")));
#elif defined(__APPLE__)
    map_set(m, cstr("os"), OBJ_VAL(cstr("macos")));
#else
    map_set(m, cstr("os"), OBJ_VAL(cstr("linux")));
#endif
    map_set(m, cstr("avx2"), BOOL_VAL(nx_has_avx2_fma() != 0));
    map_set(m, cstr("arm64_jit_ready"), VAL_TRUE);
    map_set(m, cstr("version"), OBJ_VAL(cstr("26.0.0")));
    vm.gc_lock--;
    return OBJ_VAL(m);
}

#define NX_MAX_WINS 8
typedef struct {
    bool open;
    bool headless;
    bool closed;
    int w, h;
    uint32_t *fb; /* 0x00RRGGBB top-down framebuffer */
#ifdef _WIN32
    HWND hwnd;
    HDC hdc;
#endif
} NxWin;
static NxWin g_wins[NX_MAX_WINS];

#ifdef _WIN32
static LRESULT CALLBACK nx_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE || msg == WM_DESTROY) {
        SetWindowLongPtrA(hwnd, GWLP_USERDATA, 1);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}
#endif

static Val bi_win_open(int argc, Val *argv) {
    int w = (argc >= 1 && as_num(argv[0]) > 0) ? (int)as_num(argv[0]) : 640;
    int h = (argc >= 2 && as_num(argv[1]) > 0) ? (int)as_num(argv[1]) : 480;
    const char *title = (argc >= 3) ? val_to_str(argv[2])->chars : "NEXUS v24 Native Window";
    bool headless = (argc >= 4) ? is_truthy(argv[3]) : false;
    if (w > 4096) w = 4096;
    if (h > 4096) h = 4096;
    int id = -1;
    for (int i = 1; i < NX_MAX_WINS; i++) { if (!g_wins[i].open) { id = i; break; } }
    if (id < 0) return num_val(-1);

    NxWin *win = &g_wins[id];
    memset(win, 0, sizeof(*win));
    win->w = w; win->h = h; win->headless = headless; win->open = true;
    win->fb = (uint32_t *)calloc((size_t)w * (size_t)h, sizeof(uint32_t));
    if (!win->fb) { win->open = false; return num_val(-1); }

#ifdef _WIN32
    if (!headless) {
        static bool cls_reg = false;
        HINSTANCE hi = GetModuleHandleA(NULL);
        if (!cls_reg) {
            WNDCLASSA wc; memset(&wc, 0, sizeof(wc));
            wc.lpfnWndProc = nx_wnd_proc;
            wc.hInstance = hi;
            wc.lpszClassName = "NEXUS_V24_WIN";
            wc.hCursor = LoadCursorA(NULL, IDC_ARROW);
            RegisterClassA(&wc);
            cls_reg = true;
        }
        RECT rc = { 0, 0, w, h };
        AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
        win->hwnd = CreateWindowExA(0, "NEXUS_V24_WIN", title, WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                    CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
                                    NULL, NULL, hi, NULL);
        if (win->hwnd) {
            SetWindowLongPtrA(win->hwnd, GWLP_USERDATA, 0);
            win->hdc = GetDC(win->hwnd);
        }
    }
#else
    (void)title;
#endif
    return num_val((double)id);
}

static Val bi_win_clear(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    int id = (int)as_num(argv[0]);
    if (id <= 0 || id >= NX_MAX_WINS || !g_wins[id].open) return VAL_FALSE;
    uint32_t col = (uint32_t)(int64_t)as_num(argv[1]);
    size_t n = (size_t)g_wins[id].w * (size_t)g_wins[id].h;
    for (size_t i = 0; i < n; i++) g_wins[id].fb[i] = col;
    return VAL_TRUE;
}

static inline void nx_put_px(NxWin *win, int x, int y, uint32_t col) {
    if (x >= 0 && x < win->w && y >= 0 && y < win->h) win->fb[(size_t)y * (size_t)win->w + (size_t)x] = col;
}

static Val bi_win_pixel(int argc, Val *argv) {
    if (argc < 4) return VAL_FALSE;
    int id = (int)as_num(argv[0]);
    if (id <= 0 || id >= NX_MAX_WINS || !g_wins[id].open) return VAL_FALSE;
    nx_put_px(&g_wins[id], (int)as_num(argv[1]), (int)as_num(argv[2]), (uint32_t)(int64_t)as_num(argv[3]));
    return VAL_TRUE;
}

static Val bi_win_get_pixel(int argc, Val *argv) {
    if (argc < 3) return num_val(0);
    int id = (int)as_num(argv[0]);
    if (id <= 0 || id >= NX_MAX_WINS || !g_wins[id].open) return num_val(0);
    int x = (int)as_num(argv[1]), y = (int)as_num(argv[2]);
    if (x < 0 || x >= g_wins[id].w || y < 0 || y >= g_wins[id].h) return num_val(0);
    return num_val((double)g_wins[id].fb[(size_t)y * (size_t)g_wins[id].w + (size_t)x]);
}

static Val bi_win_rect(int argc, Val *argv) {
    if (argc < 6) return VAL_FALSE;
    int id = (int)as_num(argv[0]);
    if (id <= 0 || id >= NX_MAX_WINS || !g_wins[id].open) return VAL_FALSE;
    NxWin *win = &g_wins[id];
    int x0 = (int)as_num(argv[1]), y0 = (int)as_num(argv[2]), rw = (int)as_num(argv[3]), rh = (int)as_num(argv[4]);
    uint32_t col = (uint32_t)(int64_t)as_num(argv[5]);
    int x1 = x0 + rw, y1 = y0 + rh;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > win->w) x1 = win->w;
    if (y1 > win->h) y1 = win->h;
    for (int y = y0; y < y1; y++) {
        uint32_t *row = win->fb + (size_t)y * (size_t)win->w;
        for (int x = x0; x < x1; x++) row[x] = col;
    }
    return VAL_TRUE;
}

static Val bi_win_line(int argc, Val *argv) {
    if (argc < 6) return VAL_FALSE;
    int id = (int)as_num(argv[0]);
    if (id <= 0 || id >= NX_MAX_WINS || !g_wins[id].open) return VAL_FALSE;
    NxWin *win = &g_wins[id];
    int x0 = (int)as_num(argv[1]), y0 = (int)as_num(argv[2]), x1 = (int)as_num(argv[3]), y1 = (int)as_num(argv[4]);
    uint32_t col = (uint32_t)(int64_t)as_num(argv[5]);
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    while (true) {
        nx_put_px(win, x0, y0, col);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
    return VAL_TRUE;
}

static Val bi_win_circle(int argc, Val *argv) {
    if (argc < 5) return VAL_FALSE;
    int id = (int)as_num(argv[0]);
    if (id <= 0 || id >= NX_MAX_WINS || !g_wins[id].open) return VAL_FALSE;
    NxWin *win = &g_wins[id];
    int cx = (int)as_num(argv[1]), cy = (int)as_num(argv[2]), r = (int)as_num(argv[3]);
    uint32_t col = (uint32_t)(int64_t)as_num(argv[4]);
    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r2) nx_put_px(win, cx + dx, cy + dy, col);
        }
    }
    return VAL_TRUE;
}

static Val bi_win_present(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    int id = (int)as_num(argv[0]);
    if (id <= 0 || id >= NX_MAX_WINS || !g_wins[id].open) return VAL_FALSE;
#ifdef _WIN32
    NxWin *win = &g_wins[id];
    if (!win->headless && win->hwnd && win->hdc) {
        BITMAPINFO bmi; memset(&bmi, 0, sizeof(bmi));
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = win->w;
        bmi.bmiHeader.biHeight = -win->h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        StretchDIBits(win->hdc, 0, 0, win->w, win->h, 0, 0, win->w, win->h, win->fb, &bmi, DIB_RGB_COLORS, SRCCOPY);
    }
#endif
    return VAL_TRUE;
}

static Val bi_win_poll(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    int id = (int)as_num(argv[0]);
    if (id <= 0 || id >= NX_MAX_WINS || !g_wins[id].open) return VAL_FALSE;
    NxWin *win = &g_wins[id];
#ifdef _WIN32
    if (!win->headless && win->hwnd) {
        MSG msg;
        while (PeekMessageA(&msg, win->hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        if (GetWindowLongPtrA(win->hwnd, GWLP_USERDATA) != 0) win->closed = true;
    }
#endif
    return BOOL_VAL(!win->closed);
}

static Val bi_win_key(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
#ifdef _WIN32
    int vk = 0;
    if (IS_NUM(argv[1])) vk = (int)as_num(argv[1]);
    else {
        ObjStr *s = val_to_str(argv[1]);
        if (s->len == 1) vk = toupper((unsigned char)s->chars[0]);
        else if (strcmp(s->chars, "ESC") == 0) vk = VK_ESCAPE;
        else if (strcmp(s->chars, "SPACE") == 0) vk = VK_SPACE;
    }
    return BOOL_VAL(vk > 0 && (GetAsyncKeyState(vk) & 0x8000) != 0);
#else
    (void)argv;
    return VAL_FALSE;
#endif
}

static Val bi_win_mouse(int argc, Val *argv) {
    vm.gc_lock++;
    ObjMap *m = new_map();
    int mx = 0, my = 0; bool down = false;
#ifdef _WIN32
    int id = (argc >= 1) ? (int)as_num(argv[0]) : 0;
    if (id > 0 && id < NX_MAX_WINS && g_wins[id].open && !g_wins[id].headless && g_wins[id].hwnd) {
        POINT pt; GetCursorPos(&pt); ScreenToClient(g_wins[id].hwnd, &pt);
        mx = pt.x; my = pt.y; down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    }
#else
    (void)argc; (void)argv;
#endif
    map_set(m, cstr("x"), num_val((double)mx));
    map_set(m, cstr("y"), num_val((double)my));
    map_set(m, cstr("down"), BOOL_VAL(down));
    vm.gc_lock--;
    return OBJ_VAL(m);
}

static Val bi_win_save_bmp(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    int id = (int)as_num(argv[0]);
    if (id <= 0 || id >= NX_MAX_WINS || !g_wins[id].open) return VAL_FALSE;
    NxWin *win = &g_wins[id];
    const char *path = val_to_str(argv[1])->chars;
    FILE *f = fopen(path, "wb");
    if (!f) return VAL_FALSE;
    uint32_t px_bytes = (uint32_t)((size_t)win->w * (size_t)win->h * 4);
    uint8_t hdr[54] = {0};
    hdr[0] = 'B'; hdr[1] = 'M';
    wal_put_u32(hdr + 2, 54u + px_bytes);
    wal_put_u32(hdr + 10, 54u);
    wal_put_u32(hdr + 14, 40u);
    wal_put_u32(hdr + 18, (uint32_t)win->w);
    wal_put_u32(hdr + 22, (uint32_t)(-win->h)); /* top-down */
    hdr[26] = 1; hdr[28] = 32;
    wal_put_u32(hdr + 34, px_bytes);
    bool ok = (fwrite(hdr, 1, 54, f) == 54 && fwrite(win->fb, 4, (size_t)win->w * (size_t)win->h, f) == (size_t)win->w * (size_t)win->h);
    fclose(f);
    return BOOL_VAL(ok);
}

static Val bi_win_close(int argc, Val *argv) {
    if (argc < 1) return VAL_FALSE;
    int id = (int)as_num(argv[0]);
    if (id <= 0 || id >= NX_MAX_WINS || !g_wins[id].open) return VAL_FALSE;
    NxWin *win = &g_wins[id];
#ifdef _WIN32
    if (win->hdc && win->hwnd) ReleaseDC(win->hwnd, win->hdc);
    if (win->hwnd) DestroyWindow(win->hwnd);
#endif
    free(win->fb);
    memset(win, 0, sizeof(*win));
    return VAL_TRUE;
}

static Val bi_gpu_export_webgpu(int argc, Val *argv) {
    if (argc < 3) return VAL_FALSE;
    ObjStr *path = val_to_str(argv[0]), *title = val_to_str(argv[1]), *wgsl = val_to_str(argv[2]);
    SB sb; sb_init(&sb, wgsl->len + 1600);
    sb_cstr(&sb, "<!DOCTYPE html><html><head><meta charset=\"utf-8\"><title>");
    sb_add(&sb, title->chars, title->len);
    sb_cstr(&sb, "</title><style>body{margin:0;background:#09090B;color:#FFF;font-family:system-ui;display:flex;flex-direction:column;align-items:center;justify-content:center;height:100vh}h2{color:#FF5500;letter-spacing:1px}canvas{border:1px solid #FF5500;border-radius:10px;background:#000}</style></head><body><h2>");
    sb_add(&sb, title->chars, title->len);
    sb_cstr(&sb, " &bull; NEXUS v24 WebGPU</h2><canvas id=\"c\" width=\"640\" height=\"360\"></canvas><pre id=\"st\" style=\"color:#AAA\">Initializing WebGPU...</pre><script>(async()=>{const st=document.getElementById('st');if(!navigator.gpu){st.textContent='WebGPU unavailable in this browser';return;}const ad=await navigator.gpu.requestAdapter();const dev=await ad.requestDevice();const wgsl=");
    Val wv = OBJ_VAL(wgsl);
    ObjStr *wj = AS_STR(bi_json_stringify(1, &wv));
    sb_add(&sb, wj->chars, wj->len);
    sb_cstr(&sb, ";const mod=dev.createShaderModule({code:wgsl});st.textContent='WebGPU WGSL Pipeline Ready ('+wgsl.length+' chars)';window.NEXUS_GPU={dev,mod};})();</script></body></html>\n");
    Val args[2] = { OBJ_VAL(path), OBJ_VAL(new_str(sb.buf, sb.len)) };
    free(sb.buf);
    return bi_write_file(2, args);
}

/* Typed C-Header FFI Dispatcher (`ffi_open_lib`, `ffi_invoke`) for `nexus bindgen` */
#define NX_MAX_FFI_LIBS 32
static void *g_ffi_libs[NX_MAX_FFI_LIBS];

static Val bi_ffi_open_lib(int argc, Val *argv) {
    if (argc < 1) return num_val(-1);
    const char *name = val_to_str(argv[0])->chars;
#ifdef _WIN32
    void *h = (void *)LoadLibraryA(name);
#else
    void *h = dlopen(name, RTLD_LAZY);
#endif
    if (!h) return num_val(-1);
    for (int i = 1; i < NX_MAX_FFI_LIBS; i++) {
        if (!g_ffi_libs[i]) { g_ffi_libs[i] = h; return num_val((double)i); }
    }
    return num_val(-1);
}

static Val bi_ffi_invoke(int argc, Val *argv) {
    if (argc < 3) return VAL_NIL;
    int hid = (int)as_num(argv[0]);
    if (hid <= 0 || hid >= NX_MAX_FFI_LIBS || !g_ffi_libs[hid]) return VAL_NIL;
    const char *sym_name = val_to_str(argv[1])->chars;
    const char *sig = val_to_str(argv[2])->chars;
    void *sym = NULL;
#ifdef _WIN32
    FARPROC fp = GetProcAddress((HMODULE)g_ffi_libs[hid], sym_name);
    memcpy(&sym, &fp, sizeof(sym));
#else
    sym = dlsym(g_ffi_libs[hid], sym_name);
#endif
    if (!sym) return VAL_NIL;

    if (strcmp(sig, "i") == 0) {
        intptr_t (*fn)(void) = NULL; memcpy(&fn, &sym, sizeof(fn));
        return num_val((double)fn());
    }
    if (strcmp(sig, "i:i") == 0 && argc >= 4) {
        intptr_t (*fn)(intptr_t) = NULL; memcpy(&fn, &sym, sizeof(fn));
        return num_val((double)fn((intptr_t)(int64_t)as_num(argv[3])));
    }
    if (strcmp(sig, "i:ii") == 0 && argc >= 5) {
        intptr_t (*fn)(intptr_t, intptr_t) = NULL; memcpy(&fn, &sym, sizeof(fn));
        return num_val((double)fn((intptr_t)(int64_t)as_num(argv[3]), (intptr_t)(int64_t)as_num(argv[4])));
    }
    if (strcmp(sig, "i:s") == 0 && argc >= 4) {
        intptr_t (*fn)(const char *) = NULL; memcpy(&fn, &sym, sizeof(fn));
        return num_val((double)fn(val_to_str(argv[3])->chars));
    }
    if (strcmp(sig, "i:ss") == 0 && argc >= 5) {
        intptr_t (*fn)(const char *, const char *) = NULL; memcpy(&fn, &sym, sizeof(fn));
        return num_val((double)fn(val_to_str(argv[3])->chars, val_to_str(argv[4])->chars));
    }
    if (strcmp(sig, "d:d") == 0 && argc >= 4) {
        double (*fn)(double) = NULL; memcpy(&fn, &sym, sizeof(fn));
        return num_val(fn(as_num(argv[3])));
    }
    if (strcmp(sig, "d:dd") == 0 && argc >= 5) {
        double (*fn)(double, double) = NULL; memcpy(&fn, &sym, sizeof(fn));
        return num_val(fn(as_num(argv[3]), as_num(argv[4])));
    }
    return VAL_NIL;
}

/* ==================== PHASE 1: FULL OUTBOUND HTTP/HTTPS CLIENT + CORE STDLIB PRIMITIVES ==================== */
static uint64_t g_nx_rng = 0x9E3779B97F4A7C15ULL;
static Val bi_nx_math_seed(int argc, Val *argv) {
    uint64_t s = (argc >= 1) ? (uint64_t)(int64_t)as_num(argv[0]) : 1ULL;
    g_nx_rng = s ? s : 0x9E3779B97F4A7C15ULL;
    return VAL_TRUE;
}
static Val bi_nx_math_rand(int argc, Val *argv) {
    (void)argc; (void)argv;
    uint64_t x = g_nx_rng;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    g_nx_rng = x;
    uint64_t r = (x * 2685821657736338717ULL) >> 11;
    return num_val((double)r * (1.0 / 9007199254740992.0));
}
static Val bi_nx_math_exp(int argc, Val *argv)  { return num_val(argc >= 1 ? exp(as_num(argv[0])) : 1.0); }
static Val bi_nx_math_log(int argc, Val *argv)  { return num_val(argc >= 1 ? log(as_num(argv[0])) : 0.0); }
static Val bi_nx_math_tanh(int argc, Val *argv) { return num_val(argc >= 1 ? tanh(as_num(argv[0])) : 0.0); }

static Val bi_nx_list_push(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_LIST)) return num_val(0);
    ObjList *l = AS_LIST(argv[0]);
    for (int i = 1; i < argc; i++) list_push(l, argv[i]);
    return num_val((double)l->len);
}
static Val bi_nx_list_pop(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_LIST)) return VAL_NIL;
    ObjList *l = AS_LIST(argv[0]);
    if (l->len == 0) return VAL_NIL;
    return l->items[--l->len];
}
static Val bi_nx_map_keys(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_MAP)) return OBJ_VAL(new_list(0));
    ObjMap *m = AS_MAP(argv[0]);
    vm.gc_lock++;
    ObjList *out = new_list(m->len > 0 ? m->len : 4);
    for (size_t i = 0; i < m->cap; i++) {
        if (m->keys[i]) list_push(out, OBJ_VAL(m->keys[i]));
    }
    vm.gc_lock--;
    return OBJ_VAL(out);
}
static Val bi_nx_map_has(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_MAP)) return VAL_FALSE;
    Val tmp = VAL_NIL;
    return BOOL_VAL(map_get(AS_MAP(argv[0]), val_to_str(argv[1]), &tmp));
}
static Val bi_nx_map_del(int argc, Val *argv) {
    if (argc < 2 || !IS_KIND(argv[0], OBJ_MAP)) return VAL_FALSE;
    return BOOL_VAL(map_del(AS_MAP(argv[0]), val_to_str(argv[1])));
}

static Val bi_nx_str_split(int argc, Val *argv) {
    if (argc < 2) return OBJ_VAL(new_list(0));
    ObjStr *s = val_to_str(argv[0]);
    ObjStr *sep = val_to_str(argv[1]);
    vm.gc_lock++;
    ObjList *out = new_list(8);
    if (sep->len == 0) {
        for (size_t i = 0; i < s->len; i++) list_push(out, OBJ_VAL(new_str(s->chars + i, 1)));
    } else {
        const char *p = s->chars;
        const char *end = s->chars + s->len;
        while (p <= end) {
            const char *f = strstr(p, sep->chars);
            if (!f) { list_push(out, OBJ_VAL(new_str(p, (size_t)(end - p)))); break; }
            list_push(out, OBJ_VAL(new_str(p, (size_t)(f - p))));
            p = f + sep->len;
        }
    }
    vm.gc_lock--;
    return OBJ_VAL(out);
}
static Val bi_nx_str_trim(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]);
    size_t a = 0, b = s->len;
    while (a < b && isspace((unsigned char)s->chars[a])) a++;
    while (b > a && isspace((unsigned char)s->chars[b - 1])) b--;
    return OBJ_VAL(new_str(s->chars + a, b - a));
}
static Val bi_nx_str_replace(int argc, Val *argv) {
    if (argc < 3) return argc >= 1 ? argv[0] : OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]), *from = val_to_str(argv[1]), *to = val_to_str(argv[2]);
    if (from->len == 0) return OBJ_VAL(s);
    SB sb; sb_init(&sb, s->len + 16);
    const char *p = s->chars, *end = s->chars + s->len;
    while (p < end) {
        const char *f = strstr(p, from->chars);
        if (!f) { sb_add(&sb, p, (size_t)(end - p)); break; }
        sb_add(&sb, p, (size_t)(f - p));
        sb_add(&sb, to->chars, to->len);
        p = f + from->len;
    }
    ObjStr *r = new_str(sb.buf, sb.len);
    free(sb.buf);
    return OBJ_VAL(r);
}
static Val bi_nx_str_lower(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]);
    char *b = (char *)malloc(s->len + 1);
    for (size_t i = 0; i < s->len; i++) b[i] = (char)tolower((unsigned char)s->chars[i]);
    b[s->len] = '\0';
    ObjStr *r = new_str(b, s->len);
    free(b);
    return OBJ_VAL(r);
}
static Val bi_nx_str_upper(int argc, Val *argv) {
    if (argc < 1) return OBJ_VAL(cstr(""));
    ObjStr *s = val_to_str(argv[0]);
    char *b = (char *)malloc(s->len + 1);
    for (size_t i = 0; i < s->len; i++) b[i] = (char)toupper((unsigned char)s->chars[i]);
    b[s->len] = '\0';
    ObjStr *r = new_str(b, s->len);
    free(b);
    return OBJ_VAL(r);
}
static Val bi_nx_str_index_of(int argc, Val *argv) {
    if (argc < 2) return num_val(-1);
    ObjStr *s = val_to_str(argv[0]), *sub = val_to_str(argv[1]);
    const char *f = strstr(s->chars, sub->chars);
    return num_val(f ? (double)(f - s->chars) : -1.0);
}

/* Unified Managed UTF-8 String 24-byte C ABI ({ ptr, len, cap } + 16B [rc, cap] header) */
typedef struct {
    int64_t rc;
    size_t cap;
} NxStrHeader;

typedef struct {
    const uint8_t *ptr;
    size_t len;
    size_t cap;
} NxStrAbi;

_Static_assert(sizeof(NxStrHeader) == 16, "NxStrHeader must be 16 bytes");
_Static_assert(sizeof(NxStrAbi) == 24, "NxStrAbi must be 24 bytes");

static NxStrAbi *nx_str_abi_box_new(const char *bytes, size_t len) {
    NxStrAbi *box = (NxStrAbi *)malloc(sizeof(NxStrAbi));
    if (!box) return NULL;
    uint8_t *raw = (uint8_t *)malloc(16 + len + 1);
    if (!raw) { free(box); return NULL; }
    NxStrHeader *hdr = (NxStrHeader *)raw;
    hdr->rc = 1;
    hdr->cap = len + 1;
    uint8_t *dst = raw + 16;
    if (len > 0 && bytes) memcpy(dst, bytes, len);
    dst[len] = 0;
    box->ptr = dst;
    box->len = len;
    box->cap = len + 1;
    return box;
}

static void nx_str_abi_drop(NxStrAbi *s) {
    if (!s) return;
    if (s->cap > 0 && s->ptr) {
        NxStrHeader *hdr = (NxStrHeader *)((const uint8_t *)s->ptr - 16);
        hdr->rc--;
        if (hdr->rc <= 0) free(hdr);
    }
    s->ptr = NULL;
    s->len = 0;
    s->cap = 0;
}

static Val bi_str_byte_len(int argc, Val *argv) {
    if (argc < 1) return num_val(0);
    ObjStr *s = val_to_str(argv[0]);
    return num_val((double)s->len);
}

static Val bi_str_byte_at(int argc, Val *argv) {
    if (argc < 2) return num_val(-1);
    ObjStr *s = val_to_str(argv[0]);
    int64_t idx = (int64_t)as_num(argv[1]);
    if (idx < 0 || (size_t)idx >= s->len) return num_val(-1);
    return num_val((double)(uint8_t)s->chars[idx]);
}

static Val bi_str_ends_with(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    ObjStr *s = val_to_str(argv[0]), *sfx = val_to_str(argv[1]);
    if (sfx->len > s->len) return VAL_FALSE;
    return (memcmp(s->chars + (s->len - sfx->len), sfx->chars, sfx->len) == 0) ? VAL_TRUE : VAL_FALSE;
}

static Val bi_str_abi_pack(int argc, Val *argv) {
    if (argc < 1) return VAL_NIL;
    ObjStr *s = val_to_str(argv[0]);
    NxStrAbi *box = nx_str_abi_box_new(s->chars, s->len);
    if (!box) return VAL_NIL;
    ObjHandle *oh = (ObjHandle *)alloc_obj(sizeof(ObjHandle), OBJ_HANDLE);
    oh->ptr = box;
    return OBJ_VAL(oh);
}

static Val bi_str_abi_unpack(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_HANDLE)) return OBJ_VAL(cstr(""));
    NxStrAbi *box = (NxStrAbi *)AS_HANDLE(argv[0])->ptr;
    if (!box || !box->ptr) return OBJ_VAL(cstr(""));
    return OBJ_VAL(new_str((const char *)box->ptr, box->len));
}

static Val bi_str_abi_rc(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_HANDLE)) return num_val(-1);
    NxStrAbi *box = (NxStrAbi *)AS_HANDLE(argv[0])->ptr;
    if (!box || box->cap == 0 || !box->ptr) return num_val(0);
    NxStrHeader *hdr = (NxStrHeader *)((const uint8_t *)box->ptr - 16);
    return num_val((double)hdr->rc);
}

static Val bi_str_abi_free(int argc, Val *argv) {
    if (argc < 1 || !IS_KIND(argv[0], OBJ_HANDLE)) return VAL_NIL;
    NxStrAbi *box = (NxStrAbi *)AS_HANDLE(argv[0])->ptr;
    if (box) {
        nx_str_abi_drop(box);
        free(box);
        AS_HANDLE(argv[0])->ptr = NULL;
    }
    return VAL_NIL;
}

static int nx_str_cmp_obj(const ObjStr *a, const ObjStr *b) {
    size_t mn = a->len < b->len ? a->len : b->len;
    int c = mn ? memcmp(a->chars, b->chars, mn) : 0;
    if (c != 0) return c;
    return (a->len < b->len) ? -1 : (a->len > b->len ? 1 : 0);
}

static void nx_http_parse_resp_headers(ObjMap *out, const char *raw) {
    if (!raw) return;
    const char *p = strstr(raw, "\r\n");
    if (!p) return;
    p += 2;
    while (*p) {
        const char *nl = strstr(p, "\r\n");
        if (!nl) nl = p + strlen(p);
        if (nl == p) break;
        const char *col = (const char *)memchr(p, ':', (size_t)(nl - p));
        if (col && col > p) {
            size_t kl = (size_t)(col - p);
            if (kl > 120) kl = 120;
            char kb[128];
            for (size_t i = 0; i < kl; i++) kb[i] = (char)tolower((unsigned char)p[i]);
            kb[kl] = '\0';
            const char *vs = col + 1;
            while (vs < nl && (*vs == ' ' || *vs == '\t')) vs++;
            map_set(out, cstr(kb), OBJ_VAL(new_str(vs, (size_t)(nl - vs))));
        }
        if (*nl == '\0') break;
        p = nl + 2;
    }
}

/* Full Outbound HTTP/HTTPS Client: http_request(method, url, headers?, body?) -> { ok, status, headers, body, error } */
static Val bi_nx_http_request(int argc, Val *argv) {
    vm.gc_lock++;
    ObjMap *res = new_map();
    ObjMap *rhdrs = new_map();
    map_set(res, cstr("ok"), VAL_FALSE);
    map_set(res, cstr("status"), num_val(0));
    map_set(res, cstr("headers"), OBJ_VAL(rhdrs));
    map_set(res, cstr("body"), OBJ_VAL(cstr("")));
    map_set(res, cstr("error"), OBJ_VAL(cstr("")));
    if (argc < 2) {
        map_set(res, cstr("error"), OBJ_VAL(cstr("http_request requires (method, url)")));
        vm.gc_lock--;
        return OBJ_VAL(res);
    }

    char *method_c = nx_strdup(val_to_str(argv[0])->chars);
    char *url_c    = nx_strdup(val_to_str(argv[1])->chars);
    SB req_hdrs; sb_init(&req_hdrs, 256);
    if (argc >= 3 && IS_KIND(argv[2], OBJ_MAP)) {
        ObjMap *hm = AS_MAP(argv[2]);
        for (size_t i = 0; i < hm->cap; i++) {
            if (!hm->keys[i]) continue;
            ObjStr *vs = val_to_str(hm->vals[i]);
            sb_add(&req_hdrs, hm->keys[i]->chars, hm->keys[i]->len);
            sb_cstr(&req_hdrs, ": ");
            sb_add(&req_hdrs, vs->chars, vs->len);
            sb_cstr(&req_hdrs, "\r\n");
        }
    }
    char *body_c = NULL;
    size_t body_len = 0;
    if (argc >= 4 && argv[3] != VAL_NIL) {
        ObjStr *bs = val_to_str(argv[3]);
        body_len = bs->len;
        body_c = (char *)malloc(body_len + 1);
        memcpy(body_c, bs->chars, body_len);
        body_c[body_len] = '\0';
    }

    int status_out = 0;
    char *resp_body = NULL;
    size_t resp_len = 0;
    char *raw_hdrs_utf8 = NULL;
    char err_msg[256] = "";

    nx_unlock(&g_vm_lock);
#ifdef _WIN32
    wchar_t wmethod[32] = {0};
    wchar_t wurl[4096] = {0};
    MultiByteToWideChar(CP_UTF8, 0, method_c, -1, wmethod, 31);
    MultiByteToWideChar(CP_UTF8, 0, url_c, -1, wurl, 4095);

    URL_COMPONENTSW uc; memset(&uc, 0, sizeof(uc));
    uc.dwStructSize = sizeof(uc);
    wchar_t whost[256] = {0}, wpath[2048] = {0}, wextra[1024] = {0};
    uc.lpszHostName = whost; uc.dwHostNameLength = 255;
    uc.lpszUrlPath  = wpath; uc.dwUrlPathLength  = 2047;
    uc.lpszExtraInfo = wextra; uc.dwExtraInfoLength = 1023;

    if (!WinHttpCrackUrl(wurl, 0, 0, &uc)) {
        snprintf(err_msg, sizeof(err_msg), "Invalid URL");
    } else {
        wchar_t wfull[3200] = {0};
        wcsncpy(wfull, wpath[0] ? wpath : L"/", 2047);
        if (wextra[0]) wcsncat(wfull, wextra, 1023);

        HINTERNET hSess = WinHttpOpen(L"NEXUS-1.0/http_request", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        HINTERNET hConn = hSess ? WinHttpConnect(hSess, whost, uc.nPort, 0) : NULL;
        DWORD rflags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hReq = hConn ? WinHttpOpenRequest(hConn, wmethod, wfull, NULL, WINHTTP_NO_REFERER,
                                                    WINHTTP_DEFAULT_ACCEPT_TYPES, rflags) : NULL;
        if (!hReq) {
            snprintf(err_msg, sizeof(err_msg), "WinHttpOpenRequest failed");
        } else {
            WinHttpSetTimeouts(hReq, 10000, 10000, 15000, 15000);
            if (req_hdrs.len > 0) {
                int wn = MultiByteToWideChar(CP_UTF8, 0, req_hdrs.buf, -1, NULL, 0);
                if (wn > 0) {
                    wchar_t *wh = (wchar_t *)calloc((size_t)wn + 1, sizeof(wchar_t));
                    MultiByteToWideChar(CP_UTF8, 0, req_hdrs.buf, -1, wh, wn);
                    WinHttpAddRequestHeaders(hReq, wh, (DWORD)-1L, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
                    free(wh);
                }
            }
            if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                    body_c ? (LPVOID)body_c : WINHTTP_NO_REQUEST_DATA,
                                    (DWORD)body_len, (DWORD)body_len, 0) ||
                !WinHttpReceiveResponse(hReq, NULL)) {
                snprintf(err_msg, sizeof(err_msg), "HTTP request failed (err=%lu)", (unsigned long)GetLastError());
            } else {
                DWORD sc = 0, sc_sz = sizeof(sc);
                if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                        WINHTTP_HEADER_NAME_BY_INDEX, &sc, &sc_sz, WINHTTP_NO_HEADER_INDEX)) {
                    status_out = (int)sc;
                }
                DWORD hbytes = 0;
                WinHttpQueryHeaders(hReq, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, NULL, &hbytes, WINHTTP_NO_HEADER_INDEX);
                if (hbytes > 0 && hbytes < 65536) {
                    wchar_t *whr = (wchar_t *)calloc(hbytes / 2 + 2, sizeof(wchar_t));
                    if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, whr, &hbytes, WINHTTP_NO_HEADER_INDEX)) {
                        int u8n = WideCharToMultiByte(CP_UTF8, 0, whr, -1, NULL, 0, NULL, NULL);
                        if (u8n > 0) {
                            raw_hdrs_utf8 = (char *)malloc((size_t)u8n + 1);
                            WideCharToMultiByte(CP_UTF8, 0, whr, -1, raw_hdrs_utf8, u8n, NULL, NULL);
                            raw_hdrs_utf8[u8n] = '\0';
                        }
                    }
                    free(whr);
                }
                size_t cap = 4096;
                resp_body = (char *)malloc(cap);
                resp_body[0] = '\0';
                while (true) {
                    DWORD avail = 0;
                    if (!WinHttpQueryDataAvailable(hReq, &avail) || avail == 0) break;
                    if (resp_len + avail > 16U * 1024U * 1024U) break;
                    if (resp_len + avail + 1 > cap) {
                        while (resp_len + avail + 1 > cap) cap *= 2;
                        resp_body = (char *)realloc(resp_body, cap);
                    }
                    DWORD got = 0;
                    if (!WinHttpReadData(hReq, resp_body + resp_len, avail, &got) || got == 0) break;
                    resp_len += (size_t)got;
                }
                resp_body[resp_len] = '\0';
            }
        }
        if (hReq) WinHttpCloseHandle(hReq);
        if (hConn) WinHttpCloseHandle(hConn);
        if (hSess) WinHttpCloseHandle(hSess);
    }
#else
    if (strncmp(url_c, "http://", 7) != 0) {
        snprintf(err_msg, sizeof(err_msg), "POSIX native http_request supports http:// (bind OpenSSL/curl for https://)");
    } else {
        const char *hp = url_c + 7;
        const char *slash = strchr(hp, '/');
        char host_port[300];
        const char *path_str = slash ? slash : "/";
        size_t hplen = slash ? (size_t)(slash - hp) : strlen(hp);
        if (hplen >= sizeof(host_port)) hplen = sizeof(host_port) - 1;
        memcpy(host_port, hp, hplen); host_port[hplen] = '\0';
        int port = 80;
        char *col = strchr(host_port, ':');
        if (col) { *col = '\0'; port = atoi(col + 1); }

        nx_sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (s == NX_BAD_SOCK) {
            snprintf(err_msg, sizeof(err_msg), "socket() failed");
        } else {
            struct sockaddr_in sa; memset(&sa, 0, sizeof(sa));
            sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t)port);
            sa.sin_addr.s_addr = (uint32_t)inet_addr(host_port);
            if (sa.sin_addr.s_addr == INADDR_NONE) {
                struct hostent *he = gethostbyname(host_port);
                if (he) memcpy(&sa.sin_addr, he->h_addr_list[0], (size_t)he->h_length);
            }
            if (connect(s, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
                snprintf(err_msg, sizeof(err_msg), "connect() failed");
            } else {
                SB req; sb_init(&req, 512 + req_hdrs.len + body_len);
                char top[1024];
                int tl = snprintf(top, sizeof(top), "%s %s HTTP/1.1\r\nHost: %s:%d\r\nConnection: close\r\nContent-Length: %zu\r\n",
                                  method_c, path_str, host_port, port, body_len);
                sb_add(&req, top, (size_t)tl);
                if (req_hdrs.len) sb_add(&req, req_hdrs.buf, req_hdrs.len);
                sb_cstr(&req, "\r\n");
                if (body_len) sb_add(&req, body_c, body_len);
                if (send(s, req.buf, req.len, 0) >= 0) {
                    size_t cap = 8192, rlen = 0;
                    char *rbuf = (char *)malloc(cap);
                    while (rlen < 16U * 1024U * 1024U) {
                        if (rlen + 4096 >= cap) { cap *= 2; rbuf = (char *)realloc(rbuf, cap); }
                        ssize_t n = recv(s, rbuf + rlen, cap - rlen - 1, 0);
                        if (n <= 0) break;
                        rlen += (size_t)n;
                    }
                    rbuf[rlen] = '\0';
                    const char *eoh = strstr(rbuf, "\r\n\r\n");
                    if (eoh) {
                        sscanf(rbuf, "HTTP/%*s %d", &status_out);
                        size_t hlen = (size_t)(eoh - rbuf) + 2;
                        raw_hdrs_utf8 = (char *)malloc(hlen + 1);
                        memcpy(raw_hdrs_utf8, rbuf, hlen); raw_hdrs_utf8[hlen] = '\0';
                        const char *bstart = eoh + 4;
                        resp_len = rlen - (size_t)(bstart - rbuf);
                        resp_body = (char *)malloc(resp_len + 1);
                        memcpy(resp_body, bstart, resp_len); resp_body[resp_len] = '\0';
                    }
                    free(rbuf);
                }
                free(req.buf);
            }
            nx_close_sock(s);
        }
    }
#endif
    nx_lock(&g_vm_lock);

    if (raw_hdrs_utf8) { nx_http_parse_resp_headers(rhdrs, raw_hdrs_utf8); free(raw_hdrs_utf8); }
    if (status_out > 0) {
        map_set(res, cstr("ok"), BOOL_VAL(status_out >= 200 && status_out < 400));
        map_set(res, cstr("status"), num_val((double)status_out));
        map_set(res, cstr("body"), OBJ_VAL(new_str(resp_body ? resp_body : "", resp_len)));
    } else if (err_msg[0]) {
        map_set(res, cstr("error"), OBJ_VAL(cstr(err_msg)));
    }

    free(resp_body);
    free(body_c);
    free(req_hdrs.buf);
    free(method_c);
    free(url_c);
    vm.gc_lock--;
    return OBJ_VAL(res);
}

static void reg_native(const char *name, NativeFn fn) {
    ObjStr *s = cstr(name);
    ObjNative *n = (ObjNative *)alloc_obj(sizeof(ObjNative), OBJ_NATIVE);
    n->name = s; n->fn = fn;
    map_set(vm.globals, s, OBJ_VAL(n));
}

typedef enum {
    TK_EOF, TK_IDENT, TK_NUM, TK_STR,
    TK_FN, TK_VAR, TK_GLOBAL, TK_AS, TK_CLASS, TK_THIS, TK_SUPER, TK_MATCH, TK_IF, TK_ELSE, TK_WHILE, TK_FOR, TK_IN,
    TK_BREAK, TK_CONT, TK_RET, TK_TRUE, TK_FALSE, TK_NIL, TK_TRY, TK_CATCH, TK_THROW, TK_IMPORT,
    TK_LP, TK_RP, TK_LB, TK_RB, TK_LBRK, TK_RBRK, TK_COMMA, TK_COLON, TK_QMARK, TK_QMARK_QMARK, TK_QMARK_DOT, TK_DOT, TK_DOTDOT, TK_FATARROW,
    TK_ASSIGN, TK_PLUSEQ, TK_MINUSEQ, TK_STAREQ, TK_SLASHEQ,
    TK_PLUS, TK_MINUS, TK_STAR, TK_SLASH, TK_MOD, TK_AMP, TK_PIPE, TK_CARET, TK_SHL, TK_SHR,
    TK_EQ, TK_NEQ, TK_LT, TK_LTE, TK_GT, TK_GTE, TK_AND, TK_OR, TK_BANG
} TokKind;

typedef struct { TokKind kind; const char *start; size_t len; double nval; int line; } Tok;
typedef struct { Tok *items; size_t len, cap; } TokVec;
static void tv_push(TokVec *v, Tok t) {
    if (v->len >= v->cap) { v->cap = v->cap ? v->cap * 2 : 256; v->items = (Tok *)realloc(v->items, v->cap * sizeof(Tok)); }
    v->items[v->len++] = t;
}

static char *g_src_bufs[64]; static int g_src_cnt = 0;
static char *g_seen_mods[64]; static int g_seen_cnt = 0;

static bool g_comp_err;
static int g_lex_depth = 0;
static void lex_range(const char *p, const char *end, const char *base_dir, TokVec *out, int *line_io) {
    if (g_comp_err) return;
    if (++g_lex_depth > 32) {
        fprintf(stderr, "[SYNTAX ERROR] line %d: string interpolation nesting limit (32) exceeded\n", *line_io);
        g_comp_err = true;
        g_lex_depth--;
        return;
    }
    int line = *line_io;
    while (p < end && *p) {
        if (*p == '\n') { line++; p++; continue; }
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == ';') { p++; continue; }
        if ((*p == '/' && p + 1 < end && p[1] == '/') || *p == '#') { while (p < end && *p && *p != '\n') p++; continue; }
        if (*p == '"') {
            const char *sc = p + 1;
            bool has_interp = false;
            while (sc < end && *sc && *sc != '"') {
                if (*sc == '\\' && sc + 1 < end && sc[1]) { sc += 2; continue; }
                if (*sc == '$' && sc + 1 < end && sc[1] == '{') { has_interp = true; break; }
                sc++;
            }
            if (!has_interp) {
                p++;
                const char *st = p;
                int sl = line;
                while (p < end && *p && *p != '"') {
                    if (*p == '\n') line++;
                    if (*p == '\\' && p + 1 < end && p[1]) p += 2;
                    else p++;
                }
                if (p >= end || *p != '"') {
                    if (!g_comp_err) {
                        fprintf(stderr, "[SYNTAX ERROR] line %d: unterminated string literal\n", sl);
                        g_comp_err = true;
                    }
                    break;
                }
                tv_push(out, (Tok){TK_STR, st, (size_t)(p - st), 0, sl});
                p++;
                continue;
            }
            p++;
            int sl = line;
            tv_push(out, (Tok){TK_LP, "(", 1, 0, sl});
            bool first_seg = true;
            while (p < end && *p && *p != '"') {
                const char *seg_s = p;
                while (p < end && *p && *p != '"') {
                    if (*p == '\n') line++;
                    if (*p == '\\' && p + 1 < end && p[1]) { p += 2; continue; }
                    if (*p == '$' && p + 1 < end && p[1] == '{') break;
                    p++;
                }
                size_t seg_l = (size_t)(p - seg_s);
                if (first_seg) {
                    tv_push(out, (Tok){TK_STR, seg_s, seg_l, 0, sl});
                    first_seg = false;
                } else if (seg_l > 0) {
                    tv_push(out, (Tok){TK_PLUS, "+", 1, 0, line});
                    tv_push(out, (Tok){TK_STR, seg_s, seg_l, 0, line});
                }
                if (p + 1 < end && *p == '$' && p[1] == '{') {
                    p += 2;
                    const char *es = p;
                    int depth = 1;
                    while (p < end && *p && depth > 0) {
                        if (*p == '"') {
                            p++;
                            while (p < end && *p && *p != '"') {
                                if (*p == '\\' && p + 1 < end && p[1]) p += 2;
                                else p++;
                            }
                            if (p < end && *p == '"') p++;
                            continue;
                        }
                        if (*p == '{') depth++;
                        else if (*p == '}') { depth--; if (depth == 0) break; }
                        if (*p == '\n') line++;
                        p++;
                    }
                    const char *ee = p;
                    if (p < end && *p == '}') p++;
                    tv_push(out, (Tok){TK_PLUS, "+", 1, 0, line});
                    tv_push(out, (Tok){TK_LP, "(", 1, 0, line});
                    lex_range(es, ee, base_dir, out, &line);
                    tv_push(out, (Tok){TK_RP, ")", 1, 0, line});
                }
            }
            if (p >= end || *p != '"') {
                if (!g_comp_err) {
                    fprintf(stderr, "[SYNTAX ERROR] line %d: unterminated interpolated string\n", sl);
                    g_comp_err = true;
                }
                break;
            }
            p++;
            tv_push(out, (Tok){TK_RP, ")", 1, 0, line});
            continue;
        }
        if (isalpha((unsigned char)*p) || *p == '_') {
            const char *st = p; while (p < end && (isalnum((unsigned char)*p) || *p == '_')) p++;
            size_t l = (size_t)(p - st); TokKind k = TK_IDENT;
            #define KW(w, tk) if (l == sizeof(w)-1 && memcmp(st, w, l) == 0) k = (tk)
            KW("fn", TK_FN); else KW("def", TK_FN); else KW("var", TK_VAR); else KW("let", TK_VAR); else KW("global", TK_GLOBAL); else KW("as", TK_AS);
            else KW("class", TK_CLASS); else KW("this", TK_THIS); else KW("super", TK_SUPER); else KW("match", TK_MATCH);
            else KW("if", TK_IF); else KW("else", TK_ELSE); else KW("while", TK_WHILE);
            else KW("for", TK_FOR); else KW("in", TK_IN); else KW("break", TK_BREAK); else KW("continue", TK_CONT);
            else KW("return", TK_RET); else KW("true", TK_TRUE); else KW("false", TK_FALSE);
            else KW("nil", TK_NIL); else KW("null", TK_NIL);
            else KW("try", TK_TRY); else KW("catch", TK_CATCH); else KW("throw", TK_THROW);
            else KW("import", TK_IMPORT); else KW("and", TK_AND); else KW("or", TK_OR); else KW("not", TK_BANG);
            #undef KW
            if (k == TK_IMPORT) {
                const char *lk = p;
                while (lk < end && (*lk == ' ' || *lk == '\t')) lk++;
                if (lk < end && *lk == '"') {
                    lk++;
                    while (lk < end && *lk && *lk != '"') {
                        if (*lk == '\\' && lk + 1 < end && lk[1]) lk += 2;
                        else lk++;
                    }
                    if (lk < end && *lk == '"') {
                        lk++;
                        while (lk < end && (*lk == ' ' || *lk == '\t')) lk++;
                        if (lk + 2 <= end && lk[0] == 'a' && lk[1] == 's' &&
                            (lk + 2 == end || isspace((unsigned char)lk[2]))) {
                            tv_push(out, (Tok){TK_IMPORT, st, l, 0, line});
                            continue;
                        }
                    }
                }
                while (*p == ' ' || *p == '\t') p++;
                if (*p == '"') {
                    p++; const char *ms = p; while (*p && *p != '"') p++;
                    char rel[512]; size_t rl = (size_t)(p - ms); if (rl > 500) rl = 500;
                    memcpy(rel, ms, rl); rel[rl] = '\0'; if (*p == '"') p++;
                    char full[700]; size_t mlen = 0; char *mbuf = NULL;
                    const char *tries[5] = { "%s%s", "%s", "nexus_modules/%s", "nexus_modules/%s.nxd", "nexus_modules/%s/src/lib.nxd" };
                    for (int ti = 0; ti < 5 && !mbuf; ti++) {
                        if (ti == 0) snprintf(full, sizeof(full), tries[ti], base_dir, rel);
                        else snprintf(full, sizeof(full), tries[ti], rel);
                        mbuf = read_all_file(full, &mlen);
                    }
                    bool seen = false;
                    for (int si = 0; si < g_seen_cnt; si++) if (strcmp(g_seen_mods[si], full) == 0) seen = true;
                    if (mbuf && !seen && g_src_cnt < 64) {
                        g_src_bufs[g_src_cnt++] = mbuf;
                        g_seen_mods[g_seen_cnt++] = nx_strdup(full);
                        char ndir[700]; snprintf(ndir, sizeof(ndir), "%s", full);
                        char *sl = strrchr(ndir, '/'), *bs = strrchr(ndir, '\\');
                        char *cut = sl > bs ? sl : bs; if (cut) cut[1] = '\0'; else ndir[0] = '\0';
                        int mline = 1;
                        lex_range(mbuf, mbuf + mlen, ndir, out, &mline);
                    } else if (mbuf) free(mbuf);
                }
                continue;
            }
            tv_push(out, (Tok){k, st, l, 0, line}); continue;
        }
        if (isdigit((unsigned char)*p)) {
            const char *np = p;
            if (np + 1 < end && np[0] == '0' && (np[1] == 'x' || np[1] == 'X')) {
                char *num_end = NULL;
                double v = (double)strtoull(p, &num_end, 16);
                if (num_end > end) num_end = (char *)end;
                tv_push(out, (Tok){TK_NUM, p, (size_t)(num_end - p), v, line});
                p = num_end;
                continue;
            }
            while (np < end && isdigit((unsigned char)*np)) np++;
            if (np + 1 < end && np[0] == '.' && isdigit((unsigned char)np[1])) {
                np++;
                while (np < end && isdigit((unsigned char)*np)) np++;
            }
            char nbuf[64];
            size_t nlen = (size_t)(np - p);
            if (nlen >= sizeof(nbuf)) nlen = sizeof(nbuf) - 1;
            memcpy(nbuf, p, nlen);
            nbuf[nlen] = '\0';
            tv_push(out, (Tok){TK_NUM, p, (size_t)(np - p), strtod(nbuf, NULL), line});
            p = np;
            continue;
        }
        TokKind k = TK_EOF; size_t step = 1;
        if (p + 1 < end && p[0]=='+'&&p[1]=='=') { k=TK_PLUSEQ; step=2; } else if (p + 1 < end && p[0]=='-'&&p[1]=='=') { k=TK_MINUSEQ; step=2; }
        else if (p + 1 < end && p[0]=='*'&&p[1]=='=') { k=TK_STAREQ; step=2; } else if (p + 1 < end && p[0]=='/'&&p[1]=='=') { k=TK_SLASHEQ; step=2; }
        else if (p + 1 < end && p[0]=='?'&&p[1]=='?') { k=TK_QMARK_QMARK; step=2; }
        else if (p + 1 < end && p[0]=='?'&&p[1]=='.') { k=TK_QMARK_DOT; step=2; }
        else if (p + 1 < end && p[0]=='.'&&p[1]=='.') { k=TK_DOTDOT; step=2; }
        else if (p + 1 < end && p[0]=='='&&p[1]=='>') { k=TK_FATARROW; step=2; }
        else if (p + 1 < end && p[0]=='='&&p[1]=='=') { k=TK_EQ; step=2; } else if (p + 1 < end && p[0]=='!'&&p[1]=='=') { k=TK_NEQ; step=2; }
        else if (p + 1 < end && p[0]=='<'&&p[1]=='<') { k=TK_SHL; step=2; } else if (p + 1 < end && p[0]=='>'&&p[1]=='>') { k=TK_SHR; step=2; }
        else if (p + 1 < end && p[0]=='<'&&p[1]=='=') { k=TK_LTE; step=2; } else if (p + 1 < end && p[0]=='>'&&p[1]=='=') { k=TK_GTE; step=2; }
        else if (p[0]=='&'&&p[1]=='&') { k=TK_AND; step=2; } else if (p[0]=='|'&&p[1]=='|') { k=TK_OR; step=2; }
        else switch (*p) {
            case '(': k=TK_LP; break; case ')': k=TK_RP; break; case '{': k=TK_LB; break; case '}': k=TK_RB; break;
            case '[': k=TK_LBRK; break; case ']': k=TK_RBRK; break; case ',': k=TK_COMMA; break;
            case ':': k=TK_COLON; break; case '?': k=TK_QMARK; break; case '.': k=TK_DOT; break; case '=': k=TK_ASSIGN; break;
            case '+': k=TK_PLUS; break; case '-': k=TK_MINUS; break; case '*': k=TK_STAR; break;
            case '/': k=TK_SLASH; break; case '%': k=TK_MOD; break; case '&': k=TK_AMP; break;
            case '|': k=TK_PIPE; break; case '^': k=TK_CARET; break; case '<': k=TK_LT; break;
            case '>': k=TK_GT; break; case '!': k=TK_BANG; break;
        }
        if (k != TK_EOF) tv_push(out, (Tok){k, p, step, 0, line});
        p += step;
    }
    *line_io = line;
    g_lex_depth--;
}

static void lex_into(const char *src, const char *base_dir, TokVec *out) {
    int line = 1;
    lex_range(src, src + strlen(src), base_dir, out, &line);
}

typedef struct { const char *name; size_t len; int depth; bool captured; } Local;
typedef struct { uint8_t index; bool is_local; } UpvalDesc;
typedef struct { int start; int breaks[64], bcnt; int conts[64], ccnt; int depth; bool is_for; } LoopCtx;

typedef struct Compiler {
    struct Compiler *enclosing;
    ObjFn *fn;
    Local locals[256]; int local_cnt; int scope_depth;
    UpvalDesc upvals[256];
    LoopCtx loops[32]; int loop_cnt;
    const char *decl_globals[32];
    size_t decl_glens[32];
    int decl_gcnt;
    bool is_method;
} Compiler;

static TokVec g_toks; static size_t g_pos = 0; static bool g_comp_err = false;
static char *g_top_globals[512]; static int g_top_gcnt = 0;

static void record_top_global(const char *s, size_t len) {
    for (int i = 0; i < g_top_gcnt; i++) if (strlen(g_top_globals[i]) == len && memcmp(g_top_globals[i], s, len) == 0) return;
    if (g_top_gcnt < 512) { char *cp = (char *)malloc(len + 1); memcpy(cp, s, len); cp[len] = '\0'; g_top_globals[g_top_gcnt++] = cp; }
}
static bool is_decl_global(Compiler *c, const char *s, size_t len) {
    for (int i = 0; i < c->decl_gcnt; i++) {
        if (c->decl_glens[i] == len && memcmp(c->decl_globals[i], s, len) == 0) return true;
    }
    return false;
}

static Tok pk(void) { return g_toks.items[g_pos]; }
static Tok pk1(void) { return g_pos + 1 < g_toks.len ? g_toks.items[g_pos + 1] : g_toks.items[g_toks.len - 1]; }
static Tok adv(void) { Tok t = pk(); if (t.kind != TK_EOF) g_pos++; return t; }
static bool mt(TokKind k) { if (pk().kind == k) { adv(); return true; } return false; }
static int g_parse_depth = 0;

static void comp_error_at(Tok t, const char *msg) {
    if (g_comp_err) return;
    g_comp_err = true;
    int col = 1;
    const char *src = (g_src_cnt > 0 && g_src_bufs[0]) ? g_src_bufs[0] : NULL;
    const char *ls = NULL, *le = NULL;
    if (src && t.line > 0) {
        const char *q = src;
        int cur_ln = 1;
        while (*q && cur_ln < t.line) { if (*q == '\n') cur_ln++; q++; }
        if (cur_ln == t.line) {
            ls = q;
            le = q;
            while (*le && *le != '\n' && *le != '\r') le++;
            if (t.start >= ls && t.start <= le) col = (int)(t.start - ls) + 1;
        }
    }
    fprintf(stderr, "[SYNTAX ERROR] line %d, col %d: %s (got '%.*s')\n",
            t.line, col, msg, (int)(t.len > 24 ? 24 : t.len), t.start);
    if (ls && le) {
        size_t ll = (size_t)(le - ls);
        if (ll > 120) ll = 120;
        fprintf(stderr, "  %4d | %.*s\n       | ", t.line, (int)ll, ls);
        int pad = (col > 1 && col <= 120) ? (col - 1) : 0;
        for (int i = 0; i < pad; i++) fputc((ls[i] == '\t') ? '\t' : ' ', stderr);
        fputc('^', stderr);
        size_t ul = (t.len > 1 && t.len < 24) ? (t.len - 1) : 0;
        for (size_t i = 0; i < ul; i++) fputc('~', stderr);
        fputc('\n', stderr);
    }
}

static void expect(TokKind k, const char *msg) {
    if (pk().kind == k) { adv(); return; }
    char buf[128];
    snprintf(buf, sizeof(buf), "expected %s", msg);
    comp_error_at(pk(), buf);
}

static void emit_b(Compiler *c, uint8_t b, int line) {
    Chunk *ch = &c->fn->chunk;
    if (ch->len >= ch->cap) { ch->cap = ch->cap ? ch->cap * 2 : 64; ch->code = (uint8_t *)realloc(ch->code, ch->cap); ch->lines = (int *)realloc(ch->lines, ch->cap * sizeof(int)); }
    ch->code[ch->len] = b; ch->lines[ch->len] = line; ch->len++;
}
static void emit_u16(Compiler *c, uint16_t v, int line) { emit_b(c, (uint8_t)(v & 0xFF), line); emit_b(c, (uint8_t)(v >> 8), line); }
static uint16_t add_const(Compiler *c, Val v) {
    Chunk *ch = &c->fn->chunk;
    for (size_t i = 0; i < ch->clen; i++) {
        if (val_eq(ch->consts[i], v) && ((IS_NUM(ch->consts[i]) && IS_NUM(v)) || (IS_OBJ(ch->consts[i]) && IS_OBJ(v) && AS_OBJ(ch->consts[i])->kind == AS_OBJ(v)->kind)))
            return (uint16_t)i;
    }
    if (ch->clen >= ch->ccap) { ch->ccap = ch->ccap ? ch->ccap * 2 : 32; ch->consts = (Val *)realloc(ch->consts, ch->ccap * sizeof(Val)); }
    ch->consts[ch->clen] = v; return (uint16_t)(ch->clen++);
}
static uint16_t str_const(Compiler *c, const char *s, size_t len) { return add_const(c, OBJ_VAL(new_str(s, len))); }
static int emit_jmp(Compiler *c, uint8_t op, int line) { emit_b(c, op, line); int off = (int)c->fn->chunk.len; emit_u16(c, 0, line); return off; }
static void patch_jmp(Compiler *c, int off) {
    int jmp = (int)c->fn->chunk.len - off - 2;
    c->fn->chunk.code[off] = (uint8_t)(jmp & 0xFF); c->fn->chunk.code[off + 1] = (uint8_t)((jmp >> 8) & 0xFF);
}
static void emit_loop(Compiler *c, int start, int line) {
    emit_b(c, OP_LOOP, line);
    int back = (int)c->fn->chunk.len - start + 2;
    emit_u16(c, (uint16_t)back, line);
}
static int add_local(Compiler *c, const char *name, size_t len) {
    if (c->local_cnt >= 255) { fprintf(stderr, "[compile] too many locals\n"); g_comp_err = true; return 0; }
    c->locals[c->local_cnt] = (Local){ name, len, c->scope_depth, false };
    return c->local_cnt++;
}
static int resolve_local(Compiler *c, const char *name, size_t len) {
    for (int i = c->local_cnt - 1; i >= 0; i--)
        if (c->locals[i].len == len && memcmp(c->locals[i].name, name, len) == 0) return i;
    return -1;
}
static int add_upval(Compiler *c, uint8_t idx, bool is_local) {
    for (int i = 0; i < c->fn->upval_cnt; i++)
        if (c->upvals[i].index == idx && c->upvals[i].is_local == is_local) return i;
    int n = c->fn->upval_cnt++; c->upvals[n] = (UpvalDesc){ idx, is_local }; return n;
}
static int resolve_upval(Compiler *c, const char *name, size_t len) {
    if (!c->enclosing) return -1;
    int l = resolve_local(c->enclosing, name, len);
    if (l >= 0) { c->enclosing->locals[l].captured = true; return add_upval(c, (uint8_t)l, true); }
    int u = resolve_upval(c->enclosing, name, len);
    if (u >= 0) return add_upval(c, (uint8_t)u, false);
    return -1;
}
static void pop_locals_to(Compiler *c, int target_depth, int line, bool shrink) {
    int i = c->local_cnt - 1;
    while (i >= 0 && c->locals[i].depth > target_depth) {
        emit_b(c, c->locals[i].captured ? OP_CLOSE_UPVAL : OP_POP, line);
        i--;
    }
    if (shrink) c->local_cnt = i + 1;
}
static ObjStr *unescape_tok(Tok t) {
    SB sb; sb_init(&sb, t.len + 8);
    for (size_t i = 0; i < t.len; i++) {
        char ch = t.start[i];
        if (ch == '\\' && i + 1 < t.len) {
            char nx = t.start[++i];
            if (nx == 'n') nx = '\n'; else if (nx == 'r') nx = '\r'; else if (nx == 't') nx = '\t';
            sb_add(&sb, &nx, 1);
        } else sb_add(&sb, &ch, 1);
    }
    ObjStr *r = new_str(sb.buf, sb.len); free(sb.buf); return r;
}

static void comp_expr(Compiler *c);
static void comp_stmt(Compiler *c);
static void comp_block(Compiler *c);

static void comp_fn_obj(Compiler *enc, const char *name, size_t nlen, bool is_method, int line) {
    Compiler sub; memset(&sub, 0, sizeof(sub));
    sub.enclosing = enc; sub.is_method = is_method;
    sub.fn = new_fn(new_str(name, nlen));
    add_local(&sub, is_method ? "this" : "", is_method ? 4 : 0);
    sub.scope_depth = 1;
    size_t def_start[16], def_end[16];
    int def_slot[16], def_cnt = 0;
    expect(TK_LP, "'('");
    while (pk().kind != TK_RP && pk().kind != TK_EOF && !g_comp_err) {
        Tok pt = adv();
        int pslot = add_local(&sub, pt.start, pt.len);
        sub.fn->arity++;
        if (mt(TK_ASSIGN)) {
            size_t ds = g_pos;
            int par = 0;
            while (pk().kind != TK_EOF) {
                TokKind tk = pk().kind;
                if (tk == TK_LP || tk == TK_LBRK || tk == TK_LB) par++;
                else if (tk == TK_RP || tk == TK_RBRK || tk == TK_RB) { if (par == 0) break; par--; }
                else if (tk == TK_COMMA && par == 0) break;
                adv();
            }
            if (def_cnt < 16) { def_slot[def_cnt] = pslot; def_start[def_cnt] = ds; def_end[def_cnt] = g_pos; def_cnt++; }
        }
        if (!mt(TK_COMMA)) break;
    }
    expect(TK_RP, "')'"); expect(TK_LB, "'{'");
    if (def_cnt > 0 && !g_comp_err) {
        size_t body_pos = g_pos;
        for (int di = 0; di < def_cnt; di++) {
            emit_b(&sub, OP_GET_LOCAL, line); emit_b(&sub, (uint8_t)def_slot[di], line);
            emit_b(&sub, OP_NIL, line); emit_b(&sub, OP_EQ, line);
            int skip_j = emit_jmp(&sub, OP_JMP_FALSE, line);
            emit_b(&sub, OP_POP, line);
            g_pos = def_start[di];
            comp_expr(&sub);
            emit_b(&sub, OP_SET_LOCAL, line); emit_b(&sub, (uint8_t)def_slot[di], line);
            patch_jmp(&sub, skip_j);
            emit_b(&sub, OP_POP, line);
            (void)def_end[di];
        }
        g_pos = body_pos;
    }
    while (pk().kind != TK_RB && pk().kind != TK_EOF && !g_comp_err) comp_stmt(&sub);
    expect(TK_RB, "'}'");
    if (is_method && nlen == 4 && memcmp(name, "init", 4) == 0) { emit_b(&sub, OP_GET_LOCAL, line); emit_b(&sub, 0, line); }
    else emit_b(&sub, OP_NIL, line);
    emit_b(&sub, OP_RETURN, line);
    uint16_t fi = add_const(enc, OBJ_VAL(sub.fn));
    emit_b(enc, OP_CLOSURE, line); emit_u16(enc, fi, line);
    for (int i = 0; i < sub.fn->upval_cnt; i++) {
        emit_b(enc, sub.upvals[i].is_local ? 1 : 0, line);
        emit_b(enc, sub.upvals[i].index, line);
    }
}

static void comp_primary(Compiler *c) {
    Tok t = adv();
    if (t.kind == TK_NUM)   { emit_b(c, OP_CONST, t.line); emit_u16(c, add_const(c, num_val(t.nval)), t.line); return; }
    if (t.kind == TK_TRUE)  { emit_b(c, OP_TRUE, t.line); return; }
    if (t.kind == TK_FALSE) { emit_b(c, OP_FALSE, t.line); return; }
    if (t.kind == TK_NIL)   { emit_b(c, OP_NIL, t.line); return; }
    if (t.kind == TK_STR)   { emit_b(c, OP_CONST, t.line); emit_u16(c, add_const(c, OBJ_VAL(unescape_tok(t))), t.line); return; }
    if (t.kind == TK_LP)    { comp_expr(c); expect(TK_RP, "')'"); return; }
    if (t.kind == TK_FN)    { comp_fn_obj(c, "<anon>", 6, false, t.line); return; }
    if (t.kind == TK_THIS) {
        int l = resolve_local(c, "this", 4);
        if (l >= 0) { emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)l, t.line); }
        else { int u = resolve_upval(c, "this", 4); emit_b(c, OP_GET_UPVAL, t.line); emit_b(c, (uint8_t)(u>=0?u:0), t.line); }
        return;
    }
    if (t.kind == TK_SUPER) {
        mt(TK_DOT);
        Tok mn = adv();
        emit_b(c, OP_GET_SUPER, mn.line);
        emit_u16(c, str_const(c, mn.start, mn.len), mn.line);
        return;
    }
    if (t.kind == TK_MATCH) {
        comp_expr(c);
        mt(TK_LB);
        int end_jmps[64];
        int end_cnt = 0;
        bool has_def = false;
        while (pk().kind != TK_RB && pk().kind != TK_EOF && !g_comp_err) {
            int ln = pk().line;
            if ((pk().kind == TK_IDENT && pk().len == 1 && pk().start[0] == '_') || pk().kind == TK_ELSE) {
                adv();
                mt(TK_FATARROW);
                has_def = true;
                emit_b(c, OP_POP, ln);
                if (pk().kind == TK_LB) { comp_block(c); emit_b(c, OP_NIL, ln); }
                else comp_expr(c);
                mt(TK_COMMA);
                if (end_cnt < 64) end_jmps[end_cnt++] = emit_jmp(c, OP_JMP, ln);
            } else {
                int hit_jmps[16];
                int hit_cnt = 0;
                int miss_jmp = -1;
                while (pk().kind != TK_FATARROW && pk().kind != TK_EOF && !g_comp_err) {
                    emit_b(c, OP_DUP, ln);
                    comp_expr(c);
                    if (mt(TK_DOTDOT)) {
                        emit_b(c, OP_GTE, ln);
                        int jf_lo = emit_jmp(c, OP_JMP_FALSE, ln);
                        emit_b(c, OP_POP, ln);
                        emit_b(c, OP_DUP, ln);
                        comp_expr(c);
                        emit_b(c, OP_LTE, ln);
                        patch_jmp(c, jf_lo);
                    } else {
                        emit_b(c, OP_EQ, ln);
                    }
                    if (mt(TK_COMMA)) {
                        if (hit_cnt < 16) hit_jmps[hit_cnt++] = emit_jmp(c, OP_JMP_TRUE, ln);
                        emit_b(c, OP_POP, ln);
                    } else {
                        miss_jmp = emit_jmp(c, OP_JMP_FALSE, ln);
                        break;
                    }
                }
                for (int hi = 0; hi < hit_cnt; hi++) patch_jmp(c, hit_jmps[hi]);
                emit_b(c, OP_POP, ln);
                mt(TK_FATARROW);
                emit_b(c, OP_POP, ln);
                if (pk().kind == TK_LB) { comp_block(c); emit_b(c, OP_NIL, ln); }
                else comp_expr(c);
                mt(TK_COMMA);
                if (end_cnt < 64) end_jmps[end_cnt++] = emit_jmp(c, OP_JMP, ln);
                if (miss_jmp >= 0) {
                    patch_jmp(c, miss_jmp);
                    emit_b(c, OP_POP, ln);
                }
            }
        }
        mt(TK_RB);
        if (!has_def) { emit_b(c, OP_POP, t.line); emit_b(c, OP_NIL, t.line); }
        for (int ei = 0; ei < end_cnt; ei++) patch_jmp(c, end_jmps[ei]);
        return;
    }
    if (t.kind == TK_LBRK) {
        uint16_t cnt = 0;
        while (pk().kind != TK_RBRK && pk().kind != TK_EOF) { comp_expr(c); cnt++; if (!mt(TK_COMMA)) break; }
        mt(TK_RBRK); emit_b(c, OP_BUILD_LIST, t.line); emit_u16(c, cnt, t.line); return;
    }
    if (t.kind == TK_LB) {
        uint16_t cnt = 0;
        while (pk().kind != TK_RB && pk().kind != TK_EOF) {
            Tok kt = adv();
            ObjStr *ks = (kt.kind == TK_STR) ? unescape_tok(kt) : new_str(kt.start, kt.len);
            emit_b(c, OP_CONST, kt.line); emit_u16(c, add_const(c, OBJ_VAL(ks)), kt.line);
            mt(TK_COLON); comp_expr(c); cnt++;
            if (!mt(TK_COMMA)) break;
        }
        mt(TK_RB); emit_b(c, OP_BUILD_MAP, t.line); emit_u16(c, cnt, t.line); return;
    }
    if (t.kind == TK_IDENT) {
        if (t.len == 3 && memcmp(t.start, "len", 3) == 0 && pk().kind == TK_LP && pk1().kind != TK_RP &&
            resolve_local(c, "len", 3) < 0 && resolve_upval(c, "len", 3) < 0) {
            adv();
            comp_expr(c);
            expect(TK_RP, "')'");
            emit_b(c, OP_LEN, t.line);
            return;
        }
        int l = resolve_local(c, t.start, t.len);
        if (l >= 0) { emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)l, t.line); return; }
        int u = resolve_upval(c, t.start, t.len);
        if (u >= 0) { emit_b(c, OP_GET_UPVAL, t.line); emit_b(c, (uint8_t)u, t.line); return; }
        emit_b(c, OP_GET_GLOBAL, t.line); emit_u16(c, str_const(c, t.start, t.len), t.line); return;
    }
    emit_b(c, OP_NIL, t.line);
}

static void comp_postfix(Compiler *c) {
    comp_primary(c);
    while (true) {
        if (mt(TK_LP)) {
            int ln = pk().line; uint8_t argc = 0;
            while (pk().kind != TK_RP && pk().kind != TK_EOF) { comp_expr(c); argc++; if (!mt(TK_COMMA)) break; }
            mt(TK_RP); emit_b(c, OP_CALL, ln); emit_b(c, argc, ln);
        } else if (mt(TK_QMARK_DOT)) {
            Tok f = adv();
            emit_b(c, OP_GET_PROP, f.line);
            emit_u16(c, str_const(c, f.start, f.len), f.line);
        } else if (mt(TK_DOT)) {
            Tok f = adv();
            if (mt(TK_ASSIGN)) { comp_expr(c); emit_b(c, OP_SET_PROP, f.line); emit_u16(c, str_const(c, f.start, f.len), f.line); }
            else if (pk().kind == TK_PLUSEQ || pk().kind == TK_MINUSEQ || pk().kind == TK_STAREQ || pk().kind == TK_SLASHEQ) {
                TokKind op = adv().kind;
                emit_b(c, OP_DUP, f.line); emit_b(c, OP_GET_PROP, f.line); emit_u16(c, str_const(c, f.start, f.len), f.line);
                comp_expr(c);
                emit_b(c, op==TK_PLUSEQ?OP_ADD:op==TK_MINUSEQ?OP_SUB:op==TK_STAREQ?OP_MUL:OP_DIV, f.line);
                emit_b(c, OP_SET_PROP, f.line); emit_u16(c, str_const(c, f.start, f.len), f.line);
            } else { emit_b(c, OP_GET_PROP, f.line); emit_u16(c, str_const(c, f.start, f.len), f.line); }
        } else if (mt(TK_LBRK)) {
            int ln = pk().line; comp_expr(c); mt(TK_RBRK);
            if (mt(TK_ASSIGN)) { comp_expr(c); emit_b(c, OP_SET_IDX, ln); }
            else if (pk().kind == TK_PLUSEQ || pk().kind == TK_MINUSEQ) {
                TokKind op = adv().kind;
                emit_b(c, OP_DUP2, ln); emit_b(c, OP_GET_IDX, ln); comp_expr(c);
                emit_b(c, op==TK_PLUSEQ?OP_ADD:OP_SUB, ln); emit_b(c, OP_SET_IDX, ln);
            } else emit_b(c, OP_GET_IDX, ln);
        } else break;
    }
}

static void comp_unary(Compiler *c) {
    if (pk().kind == TK_MINUS) { int ln = adv().line; comp_unary(c); emit_b(c, OP_NEG, ln); return; }
    if (pk().kind == TK_BANG)  { int ln = adv().line; comp_unary(c); emit_b(c, OP_NOT, ln); return; }
    comp_postfix(c);
}
static void comp_mul(Compiler *c) {
    comp_unary(c);
    while (pk().kind == TK_STAR || pk().kind == TK_SLASH || pk().kind == TK_MOD) {
        Tok op = adv(); comp_unary(c);
        emit_b(c, op.kind==TK_STAR?OP_MUL:op.kind==TK_SLASH?OP_DIV:OP_MOD, op.line);
    }
}
static void comp_add(Compiler *c) {
    comp_mul(c);
    while (pk().kind == TK_PLUS || pk().kind == TK_MINUS) {
        Tok op = adv(); comp_mul(c);
        emit_b(c, op.kind==TK_PLUS?OP_ADD:OP_SUB, op.line);
    }
}
static void comp_shift(Compiler *c) {
    comp_add(c);
    while (pk().kind == TK_SHL || pk().kind == TK_SHR) {
        Tok op = adv(); comp_add(c);
        emit_b(c, op.kind == TK_SHL ? OP_SHL : OP_SHR, op.line);
    }
}
static void comp_bit_and(Compiler *c) {
    comp_shift(c);
    while (pk().kind == TK_AMP) { Tok op = adv(); comp_shift(c); emit_b(c, OP_BIT_AND, op.line); }
}
static void comp_bit_xor(Compiler *c) {
    comp_bit_and(c);
    while (pk().kind == TK_CARET) { Tok op = adv(); comp_bit_and(c); emit_b(c, OP_BIT_XOR, op.line); }
}
static void comp_bit_or(Compiler *c) {
    comp_bit_xor(c);
    while (pk().kind == TK_PIPE) { Tok op = adv(); comp_bit_xor(c); emit_b(c, OP_BIT_OR, op.line); }
}
static void comp_cmp(Compiler *c) {
    comp_bit_or(c);
    while (pk().kind == TK_LT || pk().kind == TK_LTE || pk().kind == TK_GT || pk().kind == TK_GTE || pk().kind == TK_IN) {
        Tok op = adv(); comp_bit_or(c);
        emit_b(c, op.kind==TK_LT?OP_LT:op.kind==TK_LTE?OP_LTE:op.kind==TK_GT?OP_GT:op.kind==TK_GTE?OP_GTE:OP_IN, op.line);
    }
}
static void comp_eq(Compiler *c) {
    comp_cmp(c);
    while (pk().kind == TK_EQ || pk().kind == TK_NEQ) {
        Tok op = adv(); comp_cmp(c); emit_b(c, op.kind==TK_EQ?OP_EQ:OP_NEQ, op.line);
    }
}
static void comp_and(Compiler *c) {
    comp_eq(c);
    while (pk().kind == TK_AND) { int ln = adv().line; int j = emit_jmp(c, OP_JMP_FALSE, ln); emit_b(c, OP_POP, ln); comp_eq(c); patch_jmp(c, j); }
}
static void comp_or(Compiler *c) {
    comp_and(c);
    while (pk().kind == TK_OR) { int ln = adv().line; int j = emit_jmp(c, OP_JMP_TRUE, ln); emit_b(c, OP_POP, ln); comp_and(c); patch_jmp(c, j); }
}
static void comp_coalesce(Compiler *c) {
    comp_or(c);
    while (mt(TK_QMARK_QMARK)) {
        int ln = pk().line;
        emit_b(c, OP_DUP, ln);
        emit_b(c, OP_NIL, ln);
        emit_b(c, OP_NEQ, ln);
        int j_keep = emit_jmp(c, OP_JMP_TRUE, ln);
        emit_b(c, OP_POP, ln);
        emit_b(c, OP_POP, ln);
        comp_or(c);
        int j_end = emit_jmp(c, OP_JMP, ln);
        patch_jmp(c, j_keep);
        emit_b(c, OP_POP, ln);
        patch_jmp(c, j_end);
    }
}
static void comp_expr(Compiler *c) {
    if (g_comp_err) return;
    if (++g_parse_depth > 96) {
        comp_error_at(pk(), "maximum expression nesting depth (96) exceeded");
        g_parse_depth--;
        return;
    }
    comp_coalesce(c);
    if (!g_comp_err && mt(TK_QMARK)) {
        int ln = pk().line;
        int jf = emit_jmp(c, OP_JMP_FALSE, ln);
        emit_b(c, OP_POP, ln);
        comp_expr(c);
        int je = emit_jmp(c, OP_JMP, ln);
        patch_jmp(c, jf);
        emit_b(c, OP_POP, ln);
        expect(TK_COLON, "':'");
        comp_expr(c);
        patch_jmp(c, je);
    }
    g_parse_depth--;
}

static void comp_block(Compiler *c) {
    if (g_comp_err) return;
    if (++g_parse_depth > 96) {
        comp_error_at(pk(), "maximum block nesting depth (96) exceeded");
        g_parse_depth--;
        return;
    }
    expect(TK_LB, "'{'"); c->scope_depth++;
    while (pk().kind != TK_RB && pk().kind != TK_EOF && !g_comp_err) comp_stmt(c);
    int ln = pk().line; expect(TK_RB, "'}'");
    c->scope_depth--;
    pop_locals_to(c, c->scope_depth, ln, true);
    g_parse_depth--;
}

static void comp_stmt(Compiler *c) {
    Tok t = pk();
    if (t.kind == TK_FN && pk1().kind == TK_IDENT) {
        adv(); Tok nm = adv();
        int l = -1;
        if (c->enclosing) { l = resolve_local(c, nm.start, nm.len); if (l < 0) { l = add_local(c, nm.start, nm.len); emit_b(c, OP_NIL, nm.line); } }
        else record_top_global(nm.start, nm.len);
        comp_fn_obj(c, nm.start, nm.len, false, nm.line);
        if (c->enclosing) { emit_b(c, OP_SET_LOCAL, nm.line); emit_b(c, (uint8_t)l, nm.line); emit_b(c, OP_POP, nm.line); }
        else { emit_b(c, OP_SET_GLOBAL, nm.line); emit_u16(c, str_const(c, nm.start, nm.len), nm.line); emit_b(c, OP_POP, nm.line); }
        return;
    }
    if (t.kind == TK_CLASS) {
        adv(); Tok nm = adv();
        if (!c->enclosing) record_top_global(nm.start, nm.len);
        emit_b(c, OP_CLASS, nm.line); emit_u16(c, str_const(c, nm.start, nm.len), nm.line);
        if (c->enclosing) { int l = add_local(c, nm.start, nm.len); (void)l; }
        else { emit_b(c, OP_SET_GLOBAL, nm.line); emit_u16(c, str_const(c, nm.start, nm.len), nm.line); }
        if (mt(TK_LT) || (pk().kind == TK_IDENT && pk().len == 7 && memcmp(pk().start, "extends", 7) == 0 && (adv(), true))) {
            Tok sn = adv();
            int sl = resolve_local(c, sn.start, sn.len);
            if (sl >= 0) { emit_b(c, OP_GET_LOCAL, sn.line); emit_b(c, (uint8_t)sl, sn.line); }
            else {
                int su = resolve_upval(c, sn.start, sn.len);
                if (su >= 0) { emit_b(c, OP_GET_UPVAL, sn.line); emit_b(c, (uint8_t)su, sn.line); }
                else { emit_b(c, OP_GET_GLOBAL, sn.line); emit_u16(c, str_const(c, sn.start, sn.len), sn.line); }
            }
            emit_b(c, OP_INHERIT, sn.line);
        }
        mt(TK_LB);
        while (pk().kind != TK_RB && pk().kind != TK_EOF) {
            mt(TK_FN); Tok mn = adv();
            comp_fn_obj(c, mn.start, mn.len, true, mn.line);
            emit_b(c, OP_METHOD, mn.line); emit_u16(c, str_const(c, mn.start, mn.len), mn.line);
        }
        mt(TK_RB);
        if (!c->enclosing) emit_b(c, OP_POP, nm.line);
        return;
    }
    if (g_comp_err) return;
    if (t.kind == TK_IMPORT) {
        adv();
        Tok modp = adv();
        if (modp.kind != TK_STR) { comp_error_at(modp, "expected module path string after 'import'"); return; }
        expect(TK_AS, "'as'");
        Tok alias = adv();
        if (alias.kind != TK_IDENT) { comp_error_at(alias, "expected module alias identifier after 'as'"); return; }
        if (!g_comp_err) {
            emit_b(c, OP_GET_GLOBAL, t.line); emit_u16(c, str_const(c, "module_load", 11), t.line);
            emit_b(c, OP_CONST, modp.line); emit_u16(c, str_const(c, modp.start, modp.len), modp.line);
            emit_b(c, OP_CALL, t.line); emit_b(c, 1, t.line);
            if (c->enclosing || c->scope_depth > 0) {
                add_local(c, alias.start, alias.len);
            } else {
                record_top_global(alias.start, alias.len);
                emit_b(c, OP_SET_GLOBAL, alias.line); emit_u16(c, str_const(c, alias.start, alias.len), alias.line);
                emit_b(c, OP_POP, alias.line);
            }
        }
        return;
    }
    if (t.kind == TK_GLOBAL) {
        adv(); Tok nm = adv();
        if (c->decl_gcnt < 32) {
            c->decl_globals[c->decl_gcnt] = nm.start;
            c->decl_glens[c->decl_gcnt] = nm.len;
            c->decl_gcnt++;
        }
        return;
    }
    if (t.kind == TK_VAR) {
        adv(); Tok nm = adv(); expect(TK_ASSIGN, "'='"); comp_expr(c);
        if (c->enclosing || c->scope_depth > 0) add_local(c, nm.start, nm.len);
        else { record_top_global(nm.start, nm.len); emit_b(c, OP_SET_GLOBAL, nm.line); emit_u16(c, str_const(c, nm.start, nm.len), nm.line); emit_b(c, OP_POP, nm.line); }
        return;
    }
    if (t.kind == TK_RET) {
        adv();
        if (pk().kind == TK_RB || pk().kind == TK_EOF) emit_b(c, OP_NIL, t.line); else comp_expr(c);
        emit_b(c, OP_RETURN, t.line); return;
    }
    if (t.kind == TK_THROW) { adv(); comp_expr(c); emit_b(c, OP_THROW, t.line); return; }
    if (t.kind == TK_TRY) {
        adv();
        int try_j = emit_jmp(c, OP_TRY_PUSH, t.line);
        comp_block(c);
        emit_b(c, OP_TRY_POP, t.line);
        int end_j = emit_jmp(c, OP_JMP, t.line);
        patch_jmp(c, try_j);
        if (mt(TK_CATCH)) {
            c->scope_depth++;
            if (pk().kind == TK_IDENT) { Tok en = adv(); add_local(c, en.start, en.len); }
            else emit_b(c, OP_POP, t.line);
            mt(TK_LB);
            while (pk().kind != TK_RB && pk().kind != TK_EOF) comp_stmt(c);
            mt(TK_RB);
            c->scope_depth--;
            pop_locals_to(c, c->scope_depth, t.line, true);
        } else emit_b(c, OP_POP, t.line);
        patch_jmp(c, end_j); return;
    }
    if (t.kind == TK_IF) {
        adv(); comp_expr(c);
        int jf = emit_jmp(c, OP_JMP_FALSE, t.line); emit_b(c, OP_POP, t.line);
        comp_block(c);
        if (mt(TK_ELSE)) {
            int je = emit_jmp(c, OP_JMP, t.line); patch_jmp(c, jf); emit_b(c, OP_POP, t.line);
            if (pk().kind == TK_IF) comp_stmt(c); else comp_block(c);
            patch_jmp(c, je);
        } else { int je = emit_jmp(c, OP_JMP, t.line); patch_jmp(c, jf); emit_b(c, OP_POP, t.line); patch_jmp(c, je); }
        return;
    }
    if (t.kind == TK_WHILE) {
        adv();
        if (c->loop_cnt >= 30) { comp_error_at(t, "too many nested loops (max 30)"); return; } LoopCtx *lp = &c->loops[c->loop_cnt++]; memset(lp, 0, sizeof(*lp));
        lp->start = (int)c->fn->chunk.len; lp->depth = c->scope_depth; lp->is_for = false;
        comp_expr(c);
        int exit_j = emit_jmp(c, OP_JMP_FALSE, t.line); emit_b(c, OP_POP, t.line);
        comp_block(c);
        emit_loop(c, lp->start, t.line);
        patch_jmp(c, exit_j); emit_b(c, OP_POP, t.line);
        for (int i = 0; i < lp->bcnt; i++) patch_jmp(c, lp->breaks[i]);
        c->loop_cnt--; return;
    }
    if (t.kind == TK_FOR) {
        adv(); Tok vnm1 = adv();
        bool two_vars = false;
        Tok vnm2 = vnm1;
        if (mt(TK_COMMA)) { two_vars = true; vnm2 = adv(); }
        expect(TK_IN, "'in'");
        c->scope_depth++;
        comp_expr(c); int s_iter = add_local(c, "$it", 3);
        int s_keys = s_iter;
        if (two_vars) {
            emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)s_iter, t.line);
            emit_b(c, OP_ITER_KEYS, t.line);
            s_keys = add_local(c, "$ks", 3);
        }
        emit_b(c, OP_CONST, t.line); emit_u16(c, add_const(c, num_val(0)), t.line); int s_idx = add_local(c, "$ix", 3);
        emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)s_keys, t.line); emit_b(c, OP_LEN, t.line); int s_len = add_local(c, "$ln", 3);

        if (c->loop_cnt >= 30) { comp_error_at(t, "too many nested loops (max 30)"); return; } LoopCtx *lp = &c->loops[c->loop_cnt++]; memset(lp, 0, sizeof(*lp));
        lp->start = (int)c->fn->chunk.len; lp->depth = c->scope_depth; lp->is_for = true;
        emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)s_idx, t.line);
        emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)s_len, t.line);
        emit_b(c, OP_LT, t.line);
        int exit_j = emit_jmp(c, OP_JMP_FALSE, t.line); emit_b(c, OP_POP, t.line);

        expect(TK_LB, "'{'"); c->scope_depth++;
        if (two_vars) {
            emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)s_keys, t.line);
            emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)s_idx, t.line);
            emit_b(c, OP_GET_IDX, t.line);
            if (c->enclosing) { add_local(c, vnm1.start, vnm1.len); }
            else { record_top_global(vnm1.start, vnm1.len); emit_b(c, OP_SET_GLOBAL, t.line); emit_u16(c, str_const(c, vnm1.start, vnm1.len), t.line); emit_b(c, OP_POP, t.line); }

            emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)s_iter, t.line);
            emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)s_keys, t.line);
            emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)s_idx, t.line);
            emit_b(c, OP_GET_IDX, t.line);
            emit_b(c, OP_GET_IDX, t.line);
            if (c->enclosing) { add_local(c, vnm2.start, vnm2.len); }
            else { record_top_global(vnm2.start, vnm2.len); emit_b(c, OP_SET_GLOBAL, t.line); emit_u16(c, str_const(c, vnm2.start, vnm2.len), t.line); emit_b(c, OP_POP, t.line); }
        } else {
            emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)s_iter, t.line);
            emit_b(c, OP_GET_LOCAL, t.line); emit_b(c, (uint8_t)s_idx, t.line);
            emit_b(c, OP_GET_IDX, t.line);
            if (c->enclosing) { add_local(c, vnm1.start, vnm1.len); }
            else { record_top_global(vnm1.start, vnm1.len); emit_b(c, OP_SET_GLOBAL, t.line); emit_u16(c, str_const(c, vnm1.start, vnm1.len), t.line); emit_b(c, OP_POP, t.line); }
        }
        while (pk().kind != TK_RB && pk().kind != TK_EOF && !g_comp_err) comp_stmt(c);
        expect(TK_RB, "'}'"); c->scope_depth--;
        pop_locals_to(c, lp->depth, t.line, true);

        for (int i = 0; i < lp->ccnt; i++) patch_jmp(c, lp->conts[i]);
        emit_b(c, OP_INC_LOCAL, t.line); emit_b(c, (uint8_t)s_idx, t.line); emit_b(c, 1, t.line);
        emit_loop(c, lp->start, t.line);
        patch_jmp(c, exit_j); emit_b(c, OP_POP, t.line);
        for (int i = 0; i < lp->bcnt; i++) patch_jmp(c, lp->breaks[i]);
        c->loop_cnt--; c->scope_depth--;
        pop_locals_to(c, c->scope_depth, t.line, true);
        return;
    }
    if (t.kind == TK_BREAK && c->loop_cnt > 0) {
        adv(); LoopCtx *lp = &c->loops[c->loop_cnt - 1];
        pop_locals_to(c, lp->depth, t.line, false);
        lp->breaks[lp->bcnt++] = emit_jmp(c, OP_JMP, t.line); return;
    }
    if (t.kind == TK_CONT && c->loop_cnt > 0) {
        adv(); LoopCtx *lp = &c->loops[c->loop_cnt - 1];
        pop_locals_to(c, lp->depth, t.line, false);
        if (lp->is_for) lp->conts[lp->ccnt++] = emit_jmp(c, OP_JMP, t.line);
        else emit_loop(c, lp->start, t.line);
        return;
    }
    if (t.kind == TK_IDENT && (pk1().kind == TK_ASSIGN || pk1().kind == TK_PLUSEQ || pk1().kind == TK_MINUSEQ || pk1().kind == TK_STAREQ || pk1().kind == TK_SLASHEQ)) {
        Tok nm = adv(); Tok op = adv();
        int l = resolve_local(c, nm.start, nm.len);
        int u = (l < 0) ? resolve_upval(c, nm.start, nm.len) : -1;
        if (l >= 0 && (op.kind == TK_PLUSEQ || op.kind == TK_MINUSEQ) && pk().kind == TK_NUM && pk().nval == 1.0 &&
            (pk1().kind == TK_RB || pk1().kind == TK_IDENT || pk1().kind == TK_IF || pk1().kind == TK_WHILE || pk1().kind == TK_FOR || pk1().kind == TK_RET || pk1().kind == TK_BREAK || pk1().kind == TK_CONT || pk1().kind == TK_EOF)) {
            adv();
            emit_b(c, OP_INC_LOCAL, op.line); emit_b(c, (uint8_t)l, op.line);
            emit_b(c, (uint8_t)(op.kind == TK_PLUSEQ ? 1 : (int8_t)-1), op.line);
            return;
        }
        if (op.kind == TK_ASSIGN) {
            comp_expr(c);
            if (l >= 0) { emit_b(c, OP_SET_LOCAL, op.line); emit_b(c, (uint8_t)l, op.line); emit_b(c, OP_POP, op.line); }
            else if (u >= 0) { emit_b(c, OP_SET_UPVAL, op.line); emit_b(c, (uint8_t)u, op.line); emit_b(c, OP_POP, op.line); }
            else if (c->enclosing && !is_decl_global(c, nm.start, nm.len)) add_local(c, nm.start, nm.len);
            else {
                record_top_global(nm.start, nm.len);
                emit_b(c, OP_SET_GLOBAL, op.line); emit_u16(c, str_const(c, nm.start, nm.len), op.line); emit_b(c, OP_POP, op.line);
            }
        } else {
            if (l >= 0) { emit_b(c, OP_GET_LOCAL, op.line); emit_b(c, (uint8_t)l, op.line); }
            else if (u >= 0) { emit_b(c, OP_GET_UPVAL, op.line); emit_b(c, (uint8_t)u, op.line); }
            else { emit_b(c, OP_GET_GLOBAL, op.line); emit_u16(c, str_const(c, nm.start, nm.len), op.line); }
            comp_expr(c);
            emit_b(c, op.kind==TK_PLUSEQ?OP_ADD:op.kind==TK_MINUSEQ?OP_SUB:op.kind==TK_STAREQ?OP_MUL:OP_DIV, op.line);
            if (l >= 0) { emit_b(c, OP_SET_LOCAL, op.line); emit_b(c, (uint8_t)l, op.line); }
            else if (u >= 0) { emit_b(c, OP_SET_UPVAL, op.line); emit_b(c, (uint8_t)u, op.line); }
            else { emit_b(c, OP_SET_GLOBAL, op.line); emit_u16(c, str_const(c, nm.start, nm.len), op.line); }
            emit_b(c, OP_POP, op.line);
        }
        return;
    }
    comp_expr(c); emit_b(c, OP_POP, t.line);
}

static ObjUpval *capture_upval(Val *local) {
    ObjUpval *prev = NULL, *cur = vm.open_upvals;
    while (cur && cur->loc > local) { prev = cur; cur = cur->next; }
    if (cur && cur->loc == local) return cur;
    ObjUpval *nu = (ObjUpval *)alloc_obj(sizeof(ObjUpval), OBJ_UPVAL);
    nu->loc = local; nu->next = cur;
    if (prev) prev->next = nu; else vm.open_upvals = nu;
    return nu;
}
static void close_upvalues(Val *last) {
    while (vm.open_upvals && vm.open_upvals->loc >= last) {
        ObjUpval *u = vm.open_upvals; u->closed = *u->loc; u->loc = &u->closed; vm.open_upvals = u->next;
    }
}
static void print_stack_trace(const char *msg) {
    fprintf(stderr, "[NEXUS RUNTIME ERROR] %s\n", msg);
    for (int i = vm.frame_cnt - 1; i >= 0; i--) {
        CallFrame *f = &vm.frames[i];
        size_t off = (size_t)(f->ip - f->cl->fn->chunk.code);
        int line = off > 0 && off - 1 < f->cl->fn->chunk.len ? f->cl->fn->chunk.lines[off - 1] : 0;
        fprintf(stderr, "  at %s() [line %d]\n", f->cl->fn->name->chars, line);
    }
}

static bool run_vm(int min_frame_depth) {
    CallFrame *frame = &vm.frames[vm.frame_cnt - 1];
    uint8_t *ip = frame->ip;
    Val *bp = frame->bp;
    Val *consts = frame->cl->fn->chunk.consts;

    static const void *JTABLE[] = {
        &&L_CONST, &&L_NIL, &&L_TRUE, &&L_FALSE, &&L_POP, &&L_DUP, &&L_DUP2,
        &&L_GET_LOCAL, &&L_SET_LOCAL, &&L_INC_LOCAL,
        &&L_GET_UPVAL, &&L_SET_UPVAL, &&L_CLOSE_UPVAL,
        &&L_GET_GLOBAL, &&L_SET_GLOBAL,
        &&L_GET_PROP, &&L_SET_PROP, &&L_GET_IDX, &&L_SET_IDX, &&L_LEN, &&L_ITER_KEYS,
        &&L_ADD, &&L_SUB, &&L_MUL, &&L_DIV, &&L_MOD, &&L_BIT_AND, &&L_BIT_OR, &&L_BIT_XOR, &&L_SHL, &&L_SHR, &&L_NEG, &&L_NOT,
        &&L_EQ, &&L_NEQ, &&L_LT, &&L_LTE, &&L_GT, &&L_GTE, &&L_IN,
        &&L_JMP, &&L_JMP_FALSE, &&L_JMP_TRUE, &&L_LOOP,
        &&L_CALL, &&L_CLOSURE, &&L_RETURN,
        &&L_BUILD_LIST, &&L_BUILD_MAP, &&L_CLASS, &&L_INHERIT, &&L_METHOD, &&L_GET_SUPER,
        &&L_TRY_PUSH, &&L_TRY_POP, &&L_THROW, &&L_HALT
    };

    #define RD_U8()  (*ip++)
    #define RD_U16() (ip += 2, (uint16_t)(ip[-2] | ((uint16_t)ip[-1] << 8)))
    #define DISPATCH() do { if (__builtin_expect(g_debug_mode, 0)) dbg_hook(frame, ip); goto *JTABLE[*ip++]; } while (0)
    #define SYNC()   do { frame->ip = ip; } while (0)
    #define LOAD_F() do { frame = &vm.frames[vm.frame_cnt - 1]; ip = frame->ip; bp = frame->bp; consts = frame->cl->fn->chunk.consts; } while (0)
    #define DO_THROW(ev) do { \
        vm.exc_val = (ev); \
        if (vm.try_cnt > 0 && vm.tries[vm.try_cnt - 1].frame_idx >= min_frame_depth) { \
            TryHandler th = vm.tries[--vm.try_cnt]; \
            close_upvalues(vm.stack + th.sp_idx); \
            vm.frame_cnt = th.frame_idx + 1; \
            vm.sp = vm.stack + th.sp_idx; \
            LOAD_F(); ip = th.catch_ip; *vm.sp++ = vm.exc_val; DISPATCH(); \
        } \
        SYNC(); print_stack_trace(val_to_str(vm.exc_val)->chars); vm.has_error = true; return false; \
    } while (0)

    DISPATCH();

    L_CONST: *vm.sp++ = consts[RD_U16()]; DISPATCH();
    L_NIL:   *vm.sp++ = VAL_NIL; DISPATCH();
    L_TRUE:  *vm.sp++ = VAL_TRUE; DISPATCH();
    L_FALSE: *vm.sp++ = VAL_FALSE; DISPATCH();
    L_POP:   vm.sp--; DISPATCH();
    L_DUP:   *vm.sp = vm.sp[-1]; vm.sp++; DISPATCH();
    L_DUP2:  vm.sp[0] = vm.sp[-2]; vm.sp[1] = vm.sp[-1]; vm.sp += 2; DISPATCH();
    L_GET_LOCAL: *vm.sp++ = bp[RD_U8()]; DISPATCH();
    L_SET_LOCAL: bp[RD_U8()] = vm.sp[-1]; DISPATCH();
    L_INC_LOCAL: { uint8_t s = RD_U8(); int8_t d = (int8_t)RD_U8(); bp[s] = num_val(as_num(bp[s]) + (double)d); DISPATCH(); }
    L_GET_UPVAL: *vm.sp++ = *frame->cl->upvals[RD_U8()]->loc; DISPATCH();
    L_SET_UPVAL: *frame->cl->upvals[RD_U8()]->loc = vm.sp[-1]; DISPATCH();
    L_CLOSE_UPVAL: close_upvalues(vm.sp - 1); vm.sp--; DISPATCH();
    L_GET_GLOBAL: { ObjStr *nm = AS_STR(consts[RD_U16()]); Val v = VAL_NIL; map_get(vm.globals, nm, &v); *vm.sp++ = v; DISPATCH(); }
    L_SET_GLOBAL: { SYNC(); map_set(vm.globals, AS_STR(consts[RD_U16()]), vm.sp[-1]); DISPATCH(); }
    L_GET_PROP: {
        SYNC();
        size_t ic_idx = ((size_t)(ip - frame->cl->fn->chunk.code)) & (NX_IC_SLOTS - 1);
        ObjStr *k = AS_STR(consts[RD_U16()]);
        Val obj = vm.sp[-1], r = VAL_NIL;
        ObjFn *cur_fn = frame->cl->fn;
        if (!cur_fn->ics) cur_fn->ics = (PropIC *)calloc(NX_IC_SLOTS, sizeof(PropIC));
        PropIC *ic = &cur_fn->ics[ic_idx];

        if (IS_KIND(obj, OBJ_INST)) {
            ObjInst *in = AS_INST(obj);
            ObjMap *mp = in->fields;
            if (ic->key == k && ic->klass == NULL && ic->slot < mp->cap &&
                mp->keys[ic->slot] && (mp->keys[ic->slot] == k || str_eq(mp->keys[ic->slot], k))) {
                r = mp->vals[ic->slot];
                g_ic_hits++;
            } else if (ic->klass == in->klass && ic->key == k && IS_KIND(ic->method, OBJ_CLOSURE)) {
                ObjClosure *mcl = AS_CLOSURE(ic->method);
                ObjBound *bd = (ObjBound *)alloc_obj(sizeof(ObjBound), OBJ_BOUND);
                bd->recv = obj;
                bd->method = mcl;
                r = OBJ_VAL(bd);
                g_ic_hits++;
            } else {
                g_ic_misses++;
                if (map_get(mp, k, &r)) {
                    size_t mask = mp->cap - 1, si = k->hash & mask;
                    while (mp->keys[si]) {
                        if (str_eq(mp->keys[si], k)) {
                            ic->map = mp; ic->ver = mp->ver; ic->key = k; ic->slot = si; ic->klass = NULL; ic->method = VAL_NIL;
                            break;
                        }
                        si = (si + 1) & mask;
                    }
                } else {
                    Val m = VAL_NIL;
                    if (map_get(in->klass->methods, k, &m) && IS_KIND(m, OBJ_CLOSURE)) {
                        ObjClosure *mcl = AS_CLOSURE(m);
                        ObjBound *bd = (ObjBound *)alloc_obj(sizeof(ObjBound), OBJ_BOUND);
                        bd->recv = obj;
                        bd->method = mcl;
                        ic->klass = in->klass; ic->key = k; ic->method = m; ic->map = NULL;
                        r = OBJ_VAL(bd);
                    }
                }
            }
        } else if (IS_KIND(obj, OBJ_MAP)) {
            ObjMap *mp = AS_MAP(obj);
            if (ic->key == k && ic->klass == NULL && ic->slot < mp->cap &&
                mp->keys[ic->slot] && (mp->keys[ic->slot] == k || str_eq(mp->keys[ic->slot], k))) {
                r = mp->vals[ic->slot];
                g_ic_hits++;
            } else {
                g_ic_misses++;
                if (map_get(mp, k, &r)) {
                    size_t mask = mp->cap - 1, si = k->hash & mask;
                    while (mp->keys[si]) {
                        if (str_eq(mp->keys[si], k)) {
                            ic->map = mp; ic->ver = mp->ver; ic->key = k; ic->slot = si; ic->klass = NULL; ic->method = VAL_NIL;
                            break;
                        }
                        si = (si + 1) & mask;
                    }
                }
            }
        }
        vm.sp[-1] = r;
        DISPATCH();
    }
    L_SET_PROP: {
        SYNC();
        size_t ic_idx = ((size_t)(ip - frame->cl->fn->chunk.code)) & (NX_IC_SLOTS - 1);
        ObjStr *k = AS_STR(consts[RD_U16()]);
        Val v = vm.sp[-1], obj = vm.sp[-2];
        ObjFn *cur_fn = frame->cl->fn;
        if (!cur_fn->ics) cur_fn->ics = (PropIC *)calloc(NX_IC_SLOTS, sizeof(PropIC));
        PropIC *ic = &cur_fn->ics[ic_idx];

        ObjMap *mp = IS_KIND(obj, OBJ_INST) ? AS_INST(obj)->fields : (IS_KIND(obj, OBJ_MAP) ? AS_MAP(obj) : NULL);
        if (mp) {
            if (ic->key == k && ic->slot < mp->cap &&
                mp->keys[ic->slot] && (mp->keys[ic->slot] == k || str_eq(mp->keys[ic->slot], k))) {
                mp->vals[ic->slot] = v;
                g_ic_hits++;
            } else {
                g_ic_misses++;
                map_set(mp, k, v);
                size_t mask = mp->cap - 1, si = k->hash & mask;
                while (mp->keys[si]) {
                    if (str_eq(mp->keys[si], k)) {
                        ic->map = mp; ic->ver = mp->ver; ic->key = k; ic->slot = si; ic->klass = NULL; ic->method = VAL_NIL;
                        break;
                    }
                    si = (si + 1) & mask;
                }
            }
        }
        vm.sp[-2] = v;
        vm.sp--;
        DISPATCH();
    }
    L_GET_IDX: {
        Val idx = vm.sp[-1], obj = vm.sp[-2], r = VAL_NIL;
        if (IS_KIND(obj, OBJ_LIST) && IS_NUM(idx)) {
            ObjList *l = AS_LIST(obj); int64_t i = (int64_t)as_num(idx);
            if (i < 0) i += (int64_t)l->len;
            if (i >= 0 && (size_t)i < l->len) r = l->items[i];
        } else if (IS_KIND(obj, OBJ_MAP)) { SYNC(); map_get(AS_MAP(obj), val_to_str(idx), &r); }
        else if (IS_KIND(obj, OBJ_INST)) { SYNC(); map_get(AS_INST(obj)->fields, val_to_str(idx), &r); }
        else if (IS_KIND(obj, OBJ_TENSOR) && IS_NUM(idx)) {
            ObjTensor *t = AS_TENSOR(obj); int64_t i = (int64_t)as_num(idx);
            if (i < 0) i += (int64_t)t->len;
            if (i >= 0 && (size_t)i < t->len) r = num_val(t->data[i]);
        } else if (IS_KIND(obj, OBJ_BYTES) && IS_NUM(idx)) {
            ObjBytes *b = AS_BYTES(obj); int64_t i = (int64_t)as_num(idx);
            if (i < 0) i += (int64_t)b->len;
            if (i >= 0 && (size_t)i < b->len) r = num_val((double)b->data[i]);
        } else if (IS_KIND(obj, OBJ_STR) && IS_NUM(idx)) {
            SYNC();
            Val args[2] = { obj, idx };
            r = bi_utf8_at(2, args);
        }
        vm.sp[-2] = r; vm.sp--; DISPATCH();
    }
    L_SET_IDX: {
        SYNC(); Val v = vm.sp[-1], idx = vm.sp[-2], obj = vm.sp[-3];
        if (IS_KIND(obj, OBJ_LIST) && IS_NUM(idx)) {
            ObjList *l = AS_LIST(obj); int64_t i = (int64_t)as_num(idx);
            if (i < 0) i += (int64_t)l->len;
            if (i >= 0 && (size_t)i < l->len) l->items[i] = v;
        } else if (IS_KIND(obj, OBJ_TENSOR) && IS_NUM(idx) && IS_NUM(v)) {
            ObjTensor *t = AS_TENSOR(obj); int64_t i = (int64_t)as_num(idx);
            if (i < 0) i += (int64_t)t->len;
            if (i >= 0 && (size_t)i < t->len) t->data[i] = as_num(v);
        } else if (IS_KIND(obj, OBJ_BYTES) && IS_NUM(idx) && IS_NUM(v)) {
            ObjBytes *b = AS_BYTES(obj); int64_t i = (int64_t)as_num(idx);
            if (i < 0) i += (int64_t)b->len;
            if (i >= 0 && (size_t)i < b->len) b->data[i] = (uint8_t)((int64_t)as_num(v) & 0xFF);
        } else if (IS_KIND(obj, OBJ_MAP)) map_set(AS_MAP(obj), val_to_str(idx), v);
        vm.sp[-3] = v; vm.sp -= 2; DISPATCH();
    }
    L_LEN: vm.sp[-1] = bi_len(1, &vm.sp[-1]); DISPATCH();
    L_ITER_KEYS: {
        SYNC();
        Val obj = vm.sp[-1];
        vm.gc_lock++;
        if (IS_KIND(obj, OBJ_MAP) || IS_KIND(obj, OBJ_INST)) {
            vm.sp[-1] = bi_keys(1, &obj);
        } else {
            size_t n = (size_t)as_num(bi_len(1, &obj));
            ObjList *l = new_list(n);
            for (size_t i = 0; i < n; i++) list_push(l, num_val((double)i));
            vm.sp[-1] = OBJ_VAL(l);
        }
        vm.gc_lock--;
        DISPATCH();
    }
    L_ADD: {
        Val a = vm.sp[-2], b = vm.sp[-1];
        if (IS_NUM(a) && IS_NUM(b)) { vm.sp[-2] = num_val(as_num(a) + as_num(b)); vm.sp--; DISPATCH(); }
        SYNC();
        if (IS_KIND(a, OBJ_STR) || IS_KIND(b, OBJ_STR)) {
            vm.gc_lock++; ObjStr *sa = val_to_str(a), *sb2 = val_to_str(b);
            SB s; sb_init(&s, sa->len + sb2->len + 1); sb_add(&s, sa->chars, sa->len); sb_add(&s, sb2->chars, sb2->len);
            vm.sp[-2] = OBJ_VAL(new_str(s.buf, s.len)); free(s.buf); vm.gc_lock--;
        } else if (IS_KIND(a, OBJ_LIST) && IS_KIND(b, OBJ_LIST)) {
            vm.gc_lock++; ObjList *la = AS_LIST(a), *lb = AS_LIST(b), *out = new_list(la->len + lb->len);
            for (size_t i = 0; i < la->len; i++) list_push(out, la->items[i]);
            for (size_t i = 0; i < lb->len; i++) list_push(out, lb->items[i]);
            vm.sp[-2] = OBJ_VAL(out); vm.gc_lock--;
        } else vm.sp[-2] = VAL_NIL;
        vm.sp--; DISPATCH();
    }
    L_SUB: vm.sp[-2] = num_val(as_num(vm.sp[-2]) - as_num(vm.sp[-1])); vm.sp--; DISPATCH();
    L_MUL: vm.sp[-2] = num_val(as_num(vm.sp[-2]) * as_num(vm.sp[-1])); vm.sp--; DISPATCH();
    L_DIV: { double d = as_num(vm.sp[-1]); vm.sp[-2] = num_val(d != 0.0 ? as_num(vm.sp[-2]) / d : 0.0); vm.sp--; DISPATCH(); }
    L_MOD:     { int64_t b = (int64_t)as_num(vm.sp[-1]); vm.sp[-2] = num_val(b ? (double)((int64_t)as_num(vm.sp[-2]) % b) : 0.0); vm.sp--; DISPATCH(); }
    L_BIT_AND: vm.sp[-2] = num_val((double)((int64_t)as_num(vm.sp[-2]) &  (int64_t)as_num(vm.sp[-1]))); vm.sp--; DISPATCH();
    L_BIT_OR:  vm.sp[-2] = num_val((double)((int64_t)as_num(vm.sp[-2]) |  (int64_t)as_num(vm.sp[-1]))); vm.sp--; DISPATCH();
    L_BIT_XOR: vm.sp[-2] = num_val((double)((int64_t)as_num(vm.sp[-2]) ^  (int64_t)as_num(vm.sp[-1]))); vm.sp--; DISPATCH();
    L_SHL:     vm.sp[-2] = num_val((double)((int64_t)as_num(vm.sp[-2]) << ((int64_t)as_num(vm.sp[-1]) & 63))); vm.sp--; DISPATCH();
    L_SHR:     vm.sp[-2] = num_val((double)((int64_t)as_num(vm.sp[-2]) >> ((int64_t)as_num(vm.sp[-1]) & 63))); vm.sp--; DISPATCH();
    L_NEG: vm.sp[-1] = num_val(-as_num(vm.sp[-1])); DISPATCH();
    L_NOT: vm.sp[-1] = BOOL_VAL(!is_truthy(vm.sp[-1])); DISPATCH();
    L_EQ:  vm.sp[-2] = BOOL_VAL(val_eq(vm.sp[-2], vm.sp[-1])); vm.sp--; DISPATCH();
    L_NEQ: vm.sp[-2] = BOOL_VAL(!val_eq(vm.sp[-2], vm.sp[-1])); vm.sp--; DISPATCH();
#define VM_REL_OP(OP) do { \
    Val a_ = vm.sp[-2], b_ = vm.sp[-1]; \
    bool r_ = (IS_KIND(a_, OBJ_STR) && IS_KIND(b_, OBJ_STR)) \
        ? (nx_str_cmp_obj(AS_STR(a_), AS_STR(b_)) OP 0) \
        : (as_num(a_) OP as_num(b_)); \
    vm.sp[-2] = BOOL_VAL(r_); vm.sp--; \
} while (0)
    L_LT:  VM_REL_OP(<);  DISPATCH();
    L_LTE: VM_REL_OP(<=); DISPATCH();
    L_GT:  VM_REL_OP(>);  DISPATCH();
    L_GTE: VM_REL_OP(>=); DISPATCH();
#undef VM_REL_OP
    L_IN: {
        Val needle = vm.sp[-2], hay = vm.sp[-1];
        bool found = false;
        if (IS_KIND(hay, OBJ_LIST)) {
            ObjList *l = AS_LIST(hay);
            for (size_t i = 0; i < l->len; i++) { if (val_eq(l->items[i], needle)) { found = true; break; } }
        } else if (IS_KIND(hay, OBJ_MAP)) {
            SYNC(); Val dummy = VAL_NIL; found = map_get(AS_MAP(hay), val_to_str(needle), &dummy);
        } else if (IS_KIND(hay, OBJ_STR)) {
            SYNC(); found = strstr(AS_STR(hay)->chars, val_to_str(needle)->chars) != NULL;
        }
        vm.sp[-2] = BOOL_VAL(found); vm.sp--; DISPATCH();
    }
    L_JMP:       { uint16_t off = RD_U16(); ip += off; DISPATCH(); }
    L_JMP_FALSE: { uint16_t off = RD_U16(); if (!is_truthy(vm.sp[-1])) ip += off; DISPATCH(); }
    L_JMP_TRUE:  { uint16_t off = RD_U16(); if (is_truthy(vm.sp[-1])) ip += off; DISPATCH(); }
    L_LOOP:      { uint16_t off = RD_U16(); ip -= off; DISPATCH(); }
    L_CALL: {
        uint8_t argc = RD_U8(); Val callee = vm.sp[-1 - argc];
        if (IS_KIND(callee, OBJ_CLOSURE)) {
            ObjClosure *cl = AS_CLOSURE(callee);
            cl->fn->call_cnt++;
            if (cl->fn->jit_state == JIT_NONE && argc == cl->fn->arity && argc <= 4) {
                uint8_t tm = 0;
                for (int k = 0; k < argc; k++) {
                    if (IS_KIND(vm.sp[-argc + k], OBJ_TENSOR)) tm |= (uint8_t)(1U << k);
                }
                if (tm != 0) jit_compile_tensor(cl->fn, tm);
                else jit_try_compile(cl->fn);
            } else if (cl->fn->jit_state == JIT_NONE) {
                jit_try_compile(cl->fn);
            }
            if (cl->fn->jit_state == JIT_TENSOR && argc == cl->fn->arity) {
                JitTensorCtx tctx;
                bool match = true;
                for (int k = 0; k < argc; k++) {
                    Val av = vm.sp[-argc + k];
                    if ((cl->fn->jit_tmask >> k) & 1) {
                        if (!IS_KIND(av, OBJ_TENSOR)) { match = false; break; }
                        tctx.tptrs[k] = AS_TENSOR(av)->data;
                        tctx.tlens[k] = (uint64_t)AS_TENSOR(av)->len;
                        tctx.fargs[k] = 0.0;
                    } else {
                        if (!IS_NUM(av)) { match = false; break; }
                        tctx.fargs[k] = as_num(av);
                        tctx.tptrs[k] = NULL;
                        tctx.tlens[k] = 0;
                    }
                }
                if (match) {
                    JitTensorFn jfn;
                    memcpy(&jfn, &cl->fn->jit_code, sizeof(jfn));
                    double jr = jfn(&tctx);
                    vm.sp -= argc + 1;
                    *vm.sp++ = num_val(jr);
                    DISPATCH();
                }
            }
            if (cl->fn->jit_state == JIT_I64 && argc == cl->fn->arity) {
                int64_t ja[4] = {0, 0, 0, 0}; bool all_i = true;
                for (int k = 0; k < argc; k++) {
                    Val av = vm.sp[-argc + k];
                    if (!IS_NUM(av) || !is_exact_i64(as_num(av))) { all_i = false; break; }
                    ja[k] = (int64_t)as_num(av);
                }
                if (all_i) {
                    JitI64Fn jfn; memcpy(&jfn, &cl->fn->jit_code, sizeof(jfn));
                    int64_t jr = jfn(ja[0], ja[1], ja[2], ja[3]);
                    vm.sp -= argc + 1; *vm.sp++ = num_val((double)jr); DISPATCH();
                }
            } else if (cl->fn->jit_state == JIT_F64 && argc == cl->fn->arity) {
                double fa[4] = {0.0, 0.0, 0.0, 0.0}; bool all_f = true;
                for (int k = 0; k < argc; k++) {
                    Val av = vm.sp[-argc + k];
                    if (!IS_NUM(av)) { all_f = false; break; }
                    fa[k] = as_num(av);
                }
                if (all_f) {
                    JitF64Fn jfn; memcpy(&jfn, &cl->fn->jit_code, sizeof(jfn));
                    double jr = jfn(fa[0], fa[1], fa[2], fa[3]);
                    vm.sp -= argc + 1; *vm.sp++ = num_val(jr); DISPATCH();
                }
            }
            if (vm.frame_cnt >= FRAMES_MAX || vm.sp + 256 >= vm.stack + STACK_MAX) DO_THROW(OBJ_VAL(cstr("Stack overflow")));
            SYNC();
            Val *nbp = vm.sp - argc - 1;
            for (int i = argc; i < cl->fn->arity; i++) *vm.sp++ = VAL_NIL;
            CallFrame *nf = &vm.frames[vm.frame_cnt++];
            nf->cl = cl; nf->ip = cl->fn->chunk.code; nf->bp = nbp;
            LOAD_F(); DISPATCH();
        } else if (IS_KIND(callee, OBJ_NATIVE)) {
            SYNC();
            Val res = AS_NATIVE(callee)->fn(argc, vm.sp - argc);
            if (vm.has_error) return false;
            vm.sp -= argc + 1; *vm.sp++ = res; DISPATCH();
        } else if (IS_KIND(callee, OBJ_BOUND)) {
            ObjBound *bd = AS_BOUND(callee); ObjClosure *cl = bd->method;
            SYNC();
            Val *nbp = vm.sp - argc - 1; *nbp = bd->recv;
            for (int i = argc; i < cl->fn->arity; i++) *vm.sp++ = VAL_NIL;
            CallFrame *nf = &vm.frames[vm.frame_cnt++];
            nf->cl = cl; nf->ip = cl->fn->chunk.code; nf->bp = nbp;
            LOAD_F(); DISPATCH();
        } else if (IS_KIND(callee, OBJ_CLASS)) {
            SYNC();
            ObjClass *k = AS_CLASS(callee); ObjInst *in = new_inst(k);
            Val *nbp = vm.sp - argc - 1; *nbp = OBJ_VAL(in);
            Val init_m = VAL_NIL;
            if (map_get(k->methods, cstr("init"), &init_m)) {
                ObjClosure *cl = AS_CLOSURE(init_m);
                for (int i = argc; i < cl->fn->arity; i++) *vm.sp++ = VAL_NIL;
                CallFrame *nf = &vm.frames[vm.frame_cnt++];
                nf->cl = cl; nf->ip = cl->fn->chunk.code; nf->bp = nbp;
                LOAD_F(); DISPATCH();
            }
            vm.sp = nbp + 1; DISPATCH();
        }
        DO_THROW(OBJ_VAL(cstr("Attempted to call a non-callable value")));
    }
    L_CLOSURE: {
        SYNC();
        ObjFn *fn = AS_FN(consts[RD_U16()]);
        ObjClosure *cl = new_closure(fn);
        *vm.sp++ = OBJ_VAL(cl);
        for (int i = 0; i < cl->upval_cnt; i++) {
            uint8_t is_l = RD_U8(), idx = RD_U8();
            cl->upvals[i] = is_l ? capture_upval(bp + idx) : frame->cl->upvals[idx];
        }
        DISPATCH();
    }
    L_RETURN: {
        Val res = *(--vm.sp);
        close_upvalues(bp);
        vm.frame_cnt--;
        if (vm.frame_cnt <= min_frame_depth) { vm.sp = bp; *vm.sp++ = res; return true; }
        vm.sp = bp; *vm.sp++ = res;
        LOAD_F(); DISPATCH();
    }
    L_BUILD_LIST: {
        SYNC(); uint16_t n = RD_U16();
        vm.gc_lock++; ObjList *l = new_list(n);
        for (uint16_t i = 0; i < n; i++) list_push(l, vm.sp[-n + i]);
        vm.sp -= n; *vm.sp++ = OBJ_VAL(l); vm.gc_lock--; DISPATCH();
    }
    L_BUILD_MAP: {
        SYNC(); uint16_t n = RD_U16();
        vm.gc_lock++; ObjMap *m = new_map();
        for (uint16_t i = 0; i < n; i++) map_set(m, AS_STR(vm.sp[-2*n + 2*i]), vm.sp[-2*n + 2*i + 1]);
        vm.sp -= 2 * n; *vm.sp++ = OBJ_VAL(m); vm.gc_lock--; DISPATCH();
    }
    L_CLASS:  { SYNC(); *vm.sp++ = OBJ_VAL(new_class(AS_STR(consts[RD_U16()]))); DISPATCH(); }
    L_INHERIT: {
        SYNC();
        Val sup = vm.sp[-1], sub = vm.sp[-2];
        if (IS_KIND(sup, OBJ_CLASS) && IS_KIND(sub, OBJ_CLASS)) {
            ObjClass *sc = AS_CLASS(sup), *dc = AS_CLASS(sub);
            dc->super = sc;
            for (size_t i = 0; i < sc->methods->cap; i++) {
                if (sc->methods->keys[i]) map_set(dc->methods, sc->methods->keys[i], sc->methods->vals[i]);
            }
        }
        vm.sp--;
        DISPATCH();
    }
    L_METHOD: {
        SYNC();
        ObjStr *mn = AS_STR(consts[RD_U16()]);
        ObjClass *k = AS_CLASS(vm.sp[-2]);
        if (IS_KIND(vm.sp[-1], OBJ_CLOSURE)) AS_CLOSURE(vm.sp[-1])->super_class = k->super;
        map_set(k->methods, mn, vm.sp[-1]);
        vm.sp--;
        DISPATCH();
    }
    L_GET_SUPER: {
        SYNC();
        ObjStr *mn = AS_STR(consts[RD_U16()]);
        ObjClass *sc = frame->cl->super_class;
        Val m = VAL_NIL;
        if (sc && map_get(sc->methods, mn, &m) && IS_KIND(m, OBJ_CLOSURE)) {
            ObjBound *bd = (ObjBound *)alloc_obj(sizeof(ObjBound), OBJ_BOUND);
            bd->recv = bp[0];
            bd->method = AS_CLOSURE(m);
            *vm.sp++ = OBJ_VAL(bd);
        } else {
            *vm.sp++ = VAL_NIL;
        }
        DISPATCH();
    }
    L_TRY_PUSH: { uint16_t off = RD_U16(); vm.tries[vm.try_cnt++] = (TryHandler){ vm.frame_cnt - 1, (int)(vm.sp - vm.stack), ip + off }; DISPATCH(); }
    L_TRY_POP:  if (vm.try_cnt > 0) vm.try_cnt--; DISPATCH();
    L_THROW:    DO_THROW(*(--vm.sp));
    L_HALT:     return true;
}

static char *read_sfx_script(void) {
    char path[1024];
#ifdef _WIN32
    if (!GetModuleFileNameA(NULL, path, sizeof(path))) return NULL;
#else
    ssize_t rl = readlink("/proc/self/exe", path, sizeof(path) - 1);
    if (rl <= 0) return NULL;
    path[rl] = '\0';
#endif
    size_t n = 0; char *raw = read_all_file(path, &n);
    if (!raw || n <= 12) { free(raw); return NULL; }
    if (memcmp(raw + n - 8, "NXDYN10!", 8) != 0) { free(raw); return NULL; }
    uint32_t slen = 0; memcpy(&slen, raw + n - 12, 4);
    if (slen == 0 || (size_t)slen + 12 > n) { free(raw); return NULL; }
    char *s = (char *)malloc(slen + 1); memcpy(s, raw + n - 12 - slen, slen); s[slen] = '\0';
    free(raw); return s;
}

/* Isolated Scoped Module Loader (import "mod" as alias / module_load(path)) */
static int nx_hex_nib(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return 0;
}

static Val bi_module_register_hex(int argc, Val *argv) {
    if (argc < 2) return VAL_FALSE;
    ObjStr *name = val_to_str(argv[0]);
    ObjStr *hex = val_to_str(argv[1]);
    size_t blen = hex->len / 2;
    char *raw = (char *)malloc(blen + 1);
    if (!raw) return VAL_FALSE;
    for (size_t i = 0; i < blen; i++) {
        raw[i] = (char)((nx_hex_nib(hex->chars[i * 2]) << 4) | nx_hex_nib(hex->chars[i * 2 + 1]));
    }
    raw[blen] = '\0';
    vm.gc_lock++;
    ObjStr *rk = cstr("__nexus_embedded_mods__");
    Val rv = VAL_NIL;
    if (!map_get(vm.globals, rk, &rv) || !IS_KIND(rv, OBJ_MAP)) {
        rv = OBJ_VAL(new_map());
        map_set(vm.globals, rk, rv);
    }
    map_set(AS_MAP(rv), name, OBJ_VAL(new_str(raw, blen)));
    vm.gc_lock--;
    free(raw);
    return VAL_TRUE;
}

static Val bi_module_load(int argc, Val *argv) {
    if (argc < 1) return VAL_NIL;
    ObjStr *req = val_to_str(argv[0]);
    char found[1024] = "";
    ObjStr *embedded_src = NULL;

    vm.gc_lock++;
    ObjStr *erk = cstr("__nexus_embedded_mods__");
    Val erv = VAL_NIL;
    if (map_get(vm.globals, erk, &erv) && IS_KIND(erv, OBJ_MAP)) {
        Val emv = VAL_NIL;
        if (map_get(AS_MAP(erv), req, &emv) && IS_KIND(emv, OBJ_STR)) {
            embedded_src = AS_STR(emv);
            snprintf(found, sizeof(found), "embedded:%s", req->chars);
        }
    }

    if (!embedded_src) {
        const char *hm = getenv("USERPROFILE");
        if (!hm) hm = getenv("HOME");
        if (!hm) hm = ".";
        char b0[1024], b1[1024], b2[1024], b3[1024], b4[1024], b5[1024], b6[1024], b7[1024];
        snprintf(b0, sizeof(b0), "%s", req->chars);
        snprintf(b1, sizeof(b1), "%s.nxd", req->chars);
        snprintf(b2, sizeof(b2), "%s%s", g_main_base_dir, req->chars);
        snprintf(b3, sizeof(b3), "%s%s.nxd", g_main_base_dir, req->chars);
        snprintf(b4, sizeof(b4), "%s/.nexus/%s.nxd", hm, req->chars);
        snprintf(b5, sizeof(b5), "%s/.nexus/std/%s.nxd", hm, req->chars);
        snprintf(b6, sizeof(b6), "nexus_modules/%s/src/lib.nxd", req->chars);
        snprintf(b7, sizeof(b7), "nexus_modules/%s/lib.nxd", req->chars);
        const char *cands[8] = { b0, b1, b2, b3, b4, b5, b6, b7 };
        for (int i = 0; i < 8; i++) {
            FILE *f = fopen(cands[i], "rb");
            if (f) { fclose(f); snprintf(found, sizeof(found), "%s", cands[i]); break; }
        }
    }
    if (!found[0]) { vm.gc_lock--; return VAL_NIL; }

    ObjStr *ckey = cstr("__nexus_modules__");
    Val cval = VAL_NIL;
    if (!map_get(vm.globals, ckey, &cval) || !IS_KIND(cval, OBJ_MAP)) {
        cval = OBJ_VAL(new_map());
        map_set(vm.globals, ckey, cval);
    }
    ObjMap *cache = AS_MAP(cval);
    ObjStr *mkey = cstr(found);
    Val cached = VAL_NIL;
    if (map_get(cache, mkey, &cached)) {
        vm.gc_lock--;
        return cached;
    }

    size_t slen = 0;
    char *msrc = embedded_src ? nx_strdup(embedded_src->chars) : read_all_file(found, &slen);
    if (embedded_src) slen = embedded_src->len;
    (void)slen;
    if (!msrc) { vm.gc_lock--; return VAL_NIL; }

    TokVec sv_toks = g_toks;
    size_t sv_pos = g_pos;
    bool sv_err = g_comp_err;
    int sv_pd = g_parse_depth;
    g_toks.items = NULL; g_toks.len = 0; g_toks.cap = 0;
    g_pos = 0; g_comp_err = false; g_parse_depth = 0;

    char mdir[600] = "";
    snprintf(mdir, sizeof(mdir), "%s", found);
    char *sl = strrchr(mdir, '/'), *bs = strrchr(mdir, '\\');
    char *cut = sl > bs ? sl : bs;
    if (cut) cut[1] = '\0'; else mdir[0] = '\0';

    lex_into(msrc, mdir, &g_toks);
    tv_push(&g_toks, (Tok){TK_EOF, "", 0, 0, 0});

    Compiler dummy_parent; memset(&dummy_parent, 0, sizeof(dummy_parent));
    Compiler mc; memset(&mc, 0, sizeof(mc));
    mc.enclosing = &dummy_parent;
    mc.fn = new_fn(mkey);
    mc.fn->arity = 1;
    add_local(&mc, "", 0);
    add_local(&mc, "$exports", 8);

    while (pk().kind != TK_EOF && !g_comp_err) comp_stmt(&mc);

    for (int li = 2; li < mc.local_cnt; li++) {
        if (mc.locals[li].depth == 0 && mc.locals[li].len > 0 && mc.locals[li].name[0] != '$' && mc.locals[li].name[0] != '_') {
            emit_b(&mc, OP_GET_LOCAL, 0); emit_b(&mc, 1, 0);
            emit_b(&mc, OP_CONST, 0); emit_u16(&mc, str_const(&mc, mc.locals[li].name, mc.locals[li].len), 0);
            emit_b(&mc, OP_GET_LOCAL, 0); emit_b(&mc, (uint8_t)li, 0);
            emit_b(&mc, OP_SET_IDX, 0);
            emit_b(&mc, OP_POP, 0);
        }
    }
    emit_b(&mc, OP_GET_LOCAL, 0); emit_b(&mc, 1, 0);
    emit_b(&mc, OP_RETURN, 0);

    bool comp_ok = !g_comp_err;
    free(g_toks.items);
    free(msrc);
    g_toks = sv_toks; g_pos = sv_pos; g_comp_err = sv_err; g_parse_depth = sv_pd;

    if (!comp_ok) { vm.gc_lock--; return VAL_NIL; }

    ObjClosure *mcl = new_closure(mc.fn);
    ObjMap *exports = new_map();
    map_set(cache, mkey, OBJ_VAL(exports));
    Val mod_arg = OBJ_VAL(exports);
    Val mod_res = VAL_NIL;
    *vm.sp++ = OBJ_VAL(mcl);
    *vm.sp++ = mod_arg;
    vm.gc_lock--;
    vm_call_sync(OBJ_VAL(mcl), 1, &mod_arg, &mod_res);
    vm.sp -= 2;
    return OBJ_VAL(exports);
}
int main(int argc, char **argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif
    memset(&vm, 0, sizeof(vm));
    nx_mutex_init(&g_vm_lock);
    vm.sp = vm.stack; vm.next_gc = 256; vm.gc_lock = 1;
    vm.globals = new_map(); vm.cli_args = new_list(8);
    for (int i = 2; i < argc; i++) list_push(vm.cli_args, OBJ_VAL(cstr(argv[i])));

    reg_native("print", bi_print); reg_native("assert", bi_assert); reg_native("len", bi_len);
    reg_native("type", bi_type); reg_native("int", bi_int); reg_native("float", bi_float);
    reg_native("str", bi_str); reg_native("push", bi_push); reg_native("pop", bi_pop);
    reg_native("keys", bi_keys); reg_native("range", bi_range); reg_native("cli_args", bi_cli_args);
    reg_native("time_ms", bi_time_ms); reg_native("gc_collect", bi_gc_collect); reg_native("gc_stats", bi_gc_stats);
    reg_native("sqrt", bi_sqrt); reg_native("sin", bi_sin); reg_native("cos", bi_cos);
    reg_native("abs", bi_abs); reg_native("floor", bi_floor); reg_native("ceil", bi_ceil);
    reg_native("exp", bi_exp); reg_native("ln", bi_ln); reg_native("pow", bi_pow);
    reg_native("str_contains", bi_str_contains); reg_native("str_starts_with", bi_str_starts);
    reg_native("str_trim", bi_str_trim); reg_native("str_upper", bi_str_upper); reg_native("str_lower", bi_str_lower);
    reg_native("str_sub", bi_str_sub); reg_native("str_split", bi_str_split); reg_native("str_join", bi_str_join);
    reg_native("str_replace", bi_str_replace);
    reg_native("json_stringify", bi_json_stringify); reg_native("json_parse", bi_json_parse);
    reg_native("read_file", bi_read_file); reg_native("write_file", bi_write_file);
    reg_native("db_new", bi_db_new); reg_native("db_insert", bi_db_insert); reg_native("db_where", bi_db_where);
    reg_native("db_save", bi_db_save); reg_native("db_load", bi_db_load);
    reg_native("sha256", bi_sha256); reg_native("base64_encode", bi_b64_enc); reg_native("base64_decode", bi_b64_dec);
    reg_native("gui_alert", bi_gui_alert); reg_native("web_save", bi_web_save); reg_native("build_target", bi_build_target);
    reg_native("gfx_init", bi_gfx_init); reg_native("gfx_clear", bi_gfx_clear); reg_native("gfx_rect", bi_gfx_rect);
    reg_native("gfx_cube", bi_gfx_cube); reg_native("gfx_save", bi_gfx_save);
    reg_native("ai_train_mlp", bi_ai_train_mlp); reg_native("ai_predict_mlp", bi_ai_predict_mlp);
    reg_native("http_serve", bi_http_serve); reg_native("http_request", bi_http_request);
    reg_native("env_get", bi_env_get); reg_native("sleep_ms", bi_sleep_ms);
    reg_native("ffi_load", bi_ffi_load); reg_native("ffi_call", bi_ffi_call); reg_native("jit_stats", bi_jit_stats);
    reg_native("tensor_new", bi_tensor_new); reg_native("tensor_from", bi_tensor_from);
    reg_native("tensor_sum", bi_tensor_sum); reg_native("tensor_dot", bi_tensor_dot);
    reg_native("tensor_add", bi_tensor_add); reg_native("tensor_mul", bi_tensor_mul);
    reg_native("tensor_scale", bi_tensor_scale); reg_native("tensor_relu", bi_tensor_relu);
    reg_native("tensor_matmul", bi_tensor_matmul);
    reg_native("fs_exists", bi_fs_exists); reg_native("fs_mkdir", bi_fs_mkdir);
    reg_native("fs_remove", bi_fs_remove); reg_native("fs_list", bi_fs_list);
    reg_native("exec_capture", bi_exec_capture);
    reg_native("map_has", bi_map_has); reg_native("map_del", bi_map_del);
    reg_native("list_slice", bi_list_slice); reg_native("list_sort", bi_list_sort);
    reg_native("list_map", bi_list_map); reg_native("list_filter", bi_list_filter);
    reg_native("cpu_cores", bi_cpu_cores);
    reg_native("https_request", bi_https_request); reg_native("http_get", bi_http_get); reg_native("http_post", bi_http_post);
    reg_native("bytes_new", bi_bytes_new); reg_native("bytes_from_str", bi_bytes_from_str); reg_native("bytes_to_str", bi_bytes_to_str);
    reg_native("bytes_read_file", bi_bytes_read_file); reg_native("bytes_write_file", bi_bytes_write_file); reg_native("bytes_u32_le", bi_bytes_u32_le);
    reg_native("regex_match", bi_regex_match); reg_native("regex_find", bi_regex_find);
    reg_native("spawn", bi_spawn); reg_native("await", bi_await);
    reg_native("chan_new", bi_chan_new); reg_native("chan_send", bi_chan_send); reg_native("chan_recv", bi_chan_recv);
    reg_native("hmac_sha256", bi_hmac_sha256); reg_native("jwt_sign", bi_jwt_sign); reg_native("jwt_verify", bi_jwt_verify);
    reg_native("ws_serve", bi_ws_serve); reg_native("ws_exchange", bi_ws_exchange);
    reg_native("kv_open", bi_kv_open); reg_native("kv_set", bi_kv_set); reg_native("kv_get", bi_kv_get);
    reg_native("kv_del", bi_kv_del); reg_native("kv_save", bi_kv_save);
    reg_native("sql_open", bi_sql_open); reg_native("sql_exec", bi_sql_exec); reg_native("sql_save", bi_sql_save);
    reg_native("crypto_random_hex", bi_crypto_random_hex); reg_native("uuid_v4", bi_uuid_v4);
    reg_native("crypto_encrypt", bi_crypto_encrypt); reg_native("crypto_decrypt", bi_crypto_decrypt);
    reg_native("time_unix", bi_time_unix); reg_native("time_iso", bi_time_iso);
    reg_native("csv_parse", bi_csv_parse); reg_native("csv_stringify", bi_csv_stringify);
    reg_native("env_get", bi_env_get); reg_native("env_set", bi_env_set); reg_native("cwd", bi_cwd);
    reg_native("path_join", bi_path_join); reg_native("path_base", bi_path_base);
    reg_native("path_dir", bi_path_dir); reg_native("path_ext", bi_path_ext);
    reg_native("math_abs", bi_math_abs); reg_native("math_sqrt", bi_math_sqrt); reg_native("math_pow", bi_math_pow);
    reg_native("math_sin", bi_math_sin); reg_native("math_cos", bi_math_cos); reg_native("math_tan", bi_math_tan);
    reg_native("math_log", bi_math_log); reg_native("math_exp", bi_math_exp);
    reg_native("math_floor", bi_math_floor); reg_native("math_ceil", bi_math_ceil); reg_native("math_round", bi_math_round);
    reg_native("math_min", bi_math_min); reg_native("math_max", bi_math_max);
    reg_native("math_clamp", bi_math_clamp); reg_native("math_random", bi_math_random);
    reg_native("compress_bytes", bi_compress_bytes); reg_native("decompress_bytes", bi_decompress_bytes);
    reg_native("compress_str", bi_compress_str); reg_native("decompress_str", bi_decompress_str);
    reg_native("list_reduce", bi_list_reduce); reg_native("list_find", bi_list_find); reg_native("list_reverse", bi_list_reverse);
    reg_native("map_values", bi_map_values); reg_native("map_merge", bi_map_merge);
    reg_native("utf8_valid", bi_utf8_valid); reg_native("utf8_len", bi_utf8_len);
    reg_native("utf8_chars", bi_utf8_chars); reg_native("utf8_at", bi_utf8_at); reg_native("utf8_slice", bi_utf8_slice);
    reg_native("module_load", bi_module_load);
    reg_native("cpu_has_avx2", bi_cpu_has_avx2);
    reg_native("ic_stats", bi_ic_stats);
    reg_native("gc_pause_ms", bi_gc_pause_ms);
    reg_native("http_serve_async", bi_http_serve_async);
    reg_native("tcp_connect", bi_tcp_connect); reg_native("tcp_send", bi_tcp_send);
    reg_native("tcp_recv", bi_tcp_recv); reg_native("tcp_close", bi_tcp_close);
    reg_native("wal_open", bi_wal_open); reg_native("wal_set", bi_wal_set);
    reg_native("wal_get", bi_wal_get); reg_native("wal_del", bi_wal_del);
    reg_native("wal_begin", bi_wal_begin); reg_native("wal_commit", bi_wal_commit);
    reg_native("wal_rollback", bi_wal_rollback); reg_native("wal_checkpoint", bi_wal_checkpoint);
    reg_native("wal_stats", bi_wal_stats); reg_native("wal_close", bi_wal_close);
    reg_native("arch_info", bi_arch_info); reg_native("jit_verify_arm64", bi_jit_verify_arm64);
    reg_native("win_open", bi_win_open); reg_native("win_clear", bi_win_clear);
    reg_native("win_pixel", bi_win_pixel); reg_native("win_get_pixel", bi_win_get_pixel);
    reg_native("win_rect", bi_win_rect); reg_native("win_line", bi_win_line); reg_native("win_circle", bi_win_circle);
    reg_native("win_present", bi_win_present); reg_native("win_poll", bi_win_poll);
    reg_native("win_key", bi_win_key); reg_native("win_mouse", bi_win_mouse);
    reg_native("win_save_bmp", bi_win_save_bmp); reg_native("win_close", bi_win_close);
    reg_native("gpu_export_webgpu", bi_gpu_export_webgpu);
    reg_native("ffi_open_lib", bi_ffi_open_lib);
    reg_native("ffi_invoke", bi_ffi_invoke);
    reg_native("module_register_hex", bi_module_register_hex);
    reg_native("http_request", bi_nx_http_request);
    reg_native("list_push", bi_nx_list_push);
    reg_native("list_pop", bi_nx_list_pop);
    reg_native("map_keys", bi_nx_map_keys);
    reg_native("map_has", bi_nx_map_has);
    reg_native("map_del", bi_nx_map_del);
    reg_native("str_split", bi_nx_str_split);
    reg_native("str_trim", bi_nx_str_trim);
    reg_native("str_replace", bi_nx_str_replace);
    reg_native("str_lower", bi_nx_str_lower);
    reg_native("str_upper", bi_nx_str_upper);
    reg_native("str_index_of", bi_nx_str_index_of);
    reg_native("str_byte_len", bi_str_byte_len);
    reg_native("str_byte_at", bi_str_byte_at);
    reg_native("str_ends_with", bi_str_ends_with);
    reg_native("str_char_len", bi_utf8_len);
    reg_native("str_utf8_len", bi_utf8_len);
    reg_native("str_utf8_at", bi_utf8_at);
    reg_native("str_utf8_slice", bi_utf8_slice);
    reg_native("str_utf8_valid", bi_utf8_valid);
    reg_native("str_abi_pack", bi_str_abi_pack);
    reg_native("str_abi_unpack", bi_str_abi_unpack);
    reg_native("str_abi_rc", bi_str_abi_rc);
    reg_native("str_abi_free", bi_str_abi_free);
    reg_native("math_exp", bi_nx_math_exp);
    reg_native("math_log", bi_nx_math_log);
    reg_native("math_tanh", bi_nx_math_tanh);
    reg_native("math_rand", bi_nx_math_rand);
    reg_native("math_seed", bi_nx_math_seed);

    char *sfx_src = read_sfx_script();
    if (!sfx_src && argc >= 2 && strcmp(argv[1], "--repl") == 0) {
        puts("NEXUS 1.0.0 Interactive REPL (type 'exit' to quit)");
        vm.gc_lock = 0;
        char line[4096];
        while (true) {
            printf("nexus> "); fflush(stdout);
            if (!fgets(line, sizeof(line), stdin)) break;
            if (strncmp(line, "exit", 4) == 0 && (line[4] == '\n' || line[4] == '\r' || line[4] == '\0')) break;
            g_toks.len = 0; g_pos = 0; g_comp_err = false; vm.has_error = false;
            lex_into(line, "", &g_toks);
            tv_push(&g_toks, (Tok){TK_EOF, "", 0, 0, 0});
            if (g_toks.len <= 1) continue;
            Compiler rc; memset(&rc, 0, sizeof(rc));
            rc.fn = new_fn(cstr("<repl>")); add_local(&rc, "", 0);
            while (pk().kind != TK_EOF && !g_comp_err) comp_stmt(&rc);
            if (!g_comp_err) {
                if (rc.fn->chunk.len > 0 && rc.fn->chunk.code[rc.fn->chunk.len - 1] == OP_POP) {
                    rc.fn->chunk.len--; /* keep top expression value to auto-print */
                    emit_b(&rc, OP_HALT, 0);
                    ObjClosure *cl = new_closure(rc.fn);
                    Val *base_sp = vm.sp;
                    *vm.sp++ = OBJ_VAL(cl);
                    vm.frames[vm.frame_cnt++] = (CallFrame){ cl, rc.fn->chunk.code, base_sp };
                    if (run_vm(0) && vm.sp > base_sp + 1 && !IS_NIL(vm.sp[-1])) {
                        Val rv = vm.sp[-1]; bi_print(1, &rv);
                    }
                    vm.frame_cnt = 0; vm.sp = vm.stack;
                } else {
                    emit_b(&rc, OP_HALT, 0);
                    ObjClosure *cl = new_closure(rc.fn);
                    *vm.sp++ = OBJ_VAL(cl);
                    vm.frames[vm.frame_cnt++] = (CallFrame){ cl, rc.fn->chunk.code, vm.stack };
                    run_vm(0);
                    vm.frame_cnt = 0; vm.sp = vm.stack;
                }
            }
        }
        free(g_toks.items); return 0;
    }

    bool check_only = false;
    bool profile_mode = false;
    const char *file_arg = NULL;
    char *src = NULL;
    char base_dir[600] = "";

    if (sfx_src) {
        src = sfx_src;
        g_main_base_dir[0] = '\0';
        for (int i = 1; i < argc; i++) list_push(vm.cli_args, OBJ_VAL(cstr(argv[i])));
    } else {
        int arg_start = 2;
        if (argc >= 3 && strcmp(argv[1], "--check") == 0) { check_only = true; file_arg = argv[2]; arg_start = 3; }
        else if (argc >= 3 && strcmp(argv[1], "--profile") == 0) { profile_mode = true; file_arg = argv[2]; arg_start = 3; }
        else if (argc >= 3 && strcmp(argv[1], "--debug") == 0) { g_debug_mode = true; g_dbg_step = true; file_arg = argv[2]; arg_start = 3; }
        else if (argc >= 4 && strcmp(argv[1], "--bp") == 0) {
            g_debug_mode = true; g_dbg_step = false; g_dbg_trace_only = true;
            char bbuf[256]; snprintf(bbuf, sizeof(bbuf), "%s", argv[2]);
            char *tok = strtok(bbuf, ",");
            while (tok) { dbg_add_bp(atoi(tok)); tok = strtok(NULL, ","); }
            file_arg = argv[3];
            arg_start = 4;
        }
        else if (argc >= 2) { file_arg = argv[1]; arg_start = 2; }
        for (int i = arg_start; i < argc; i++) list_push(vm.cli_args, OBJ_VAL(cstr(argv[i])));

        if (file_arg) {
            size_t n = 0; src = read_all_file(file_arg, &n);
            snprintf(base_dir, sizeof(base_dir), "%s", file_arg);
            char *sl = strrchr(base_dir, '/'), *bs = strrchr(base_dir, '\\');
            char *cut = sl > bs ? sl : bs; if (cut) cut[1] = '\0'; else base_dir[0] = '\0';
            snprintf(g_main_base_dir, sizeof(g_main_base_dir), "%s", base_dir);
        }
    }
    if (!src) { puts("NEXUS 1.0.0 Native JIT+GC Runtime -- Usage: nexus-dyn.exe [--check|--profile|--debug|--repl] <app.nxd> [args...]"); return 1; }
    g_dbg_src = src;
    g_src_bufs[g_src_cnt++] = src;

    lex_into(src, base_dir, &g_toks);
    tv_push(&g_toks, (Tok){TK_EOF, "", 0, 0, 0});

    Compiler root; memset(&root, 0, sizeof(root));
    root.fn = new_fn(cstr("<main>"));
    add_local(&root, "", 0);
    while (pk().kind != TK_EOF && !g_comp_err) comp_stmt(&root);
    emit_b(&root, OP_HALT, 0);
    if (g_comp_err) return 1;
    if (check_only) {
        printf("[CHECK OK] %s (%zu tokens, %zu bytecode bytes)\n", file_arg, g_toks.len, root.fn->chunk.len);
        free(g_toks.items);
        for (int i = 0; i < g_src_cnt; i++) free(g_src_bufs[i]);
        return 0;
    }

    ObjClosure *main_cl = new_closure(root.fn);
    *vm.sp++ = OBJ_VAL(main_cl);
    vm.frames[vm.frame_cnt++] = (CallFrame){ main_cl, root.fn->chunk.code, vm.stack };
    vm.gc_lock = 0;

    nx_lock(&g_vm_lock);
    bool ok = run_vm(0);
    nx_unlock(&g_vm_lock);
    if (profile_mode) {
        puts("--- [NEXUS v26.0.0 JIT & CALL PROFILE] ---");
        for (Obj *o = vm.objs; o; o = o->next) {
            if (o->kind == OBJ_FN) {
                ObjFn *f = (ObjFn *)o;
                if (f->call_cnt == 0) continue;
                const char *tier = f->jit_state == JIT_I64 ? "JIT_I64"
                                 : f->jit_state == JIT_F64 ? "JIT_F64"
                                 : f->jit_state == JIT_TENSOR ? "JIT_TENSOR" : "BYTECODE";
                printf("[PROFILE] fn=%s tier=%s calls=%llu bc_bytes=%zu\n",
                       f->name->chars, tier, (unsigned long long)f->call_cnt, f->chunk.len);
            }
        }
        bi_jit_stats(0, NULL);
        bi_gc_stats(0, NULL);
    }
    free(vm.gfb); free(vm.gzb); free(g_toks.items);
    for (int i = 0; i < g_src_cnt; i++) free(g_src_bufs[i]);
    return (ok && !vm.has_error) ? 0 : 1;
}