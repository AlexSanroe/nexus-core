# NEXUS v10.1.0 Language Specification

## Dynamic GC Tier (`.nxd`)
- **Types**: `nil`, `bool`, `int`, `float`, `string`, `list`, `map` (automatic Mark-and-Sweep GC).
- **Syntax**: `import "file.nxd"`, `fn f(a, b) { ... }`, `if`/`else`, `while`, `for x in list`, `try { ... } catch e { ... }`, `throw expr`.
- **Built-ins**: `json_parse`, `json_stringify`, `http_serve`, `str_split`, `str_join`, `str_replace`, `str_trim`, `str_contains`, `str_starts_with`, `str_upper`, `str_lower`, `str_sub`, `read_file`, `write_file`, `sha256`, `base64_encode`, `base64_decode`, `ai_train_mlp`, `ai_predict_mlp`, `gfx_init`/`gfx_cube`/`gfx_rect`/`gfx_save`, `web_save`, `gui_alert`, `db_new`/`db_insert`/`db_where`, `build_target`, `cli_args`, `time_ms`, `gc_collect`, `gc_stats`.

## Systems Static Tier (`.nx`)
- **Types**: `i8`..`i64`, `u8`..`u64`, `f32`, `f64`, `bool`, `usize`, `ptr<T>`, `slice<T>`, `[T; N]`, structs, tagged unions, generics, traits, operator overloading, callable functors (`op_call`), anonymous lambdas, `if`/`match` value expressions, and `try` error propagation.
- **Memory**: Deterministic RAII `fn drop(mut self)`, `defer`, arenas, runtime bounds checks, `unsafe` FFI isolation, and `std/gc`.