# NEXUS 1.0.0 Standard Library Reference

| Category | Built-in Functions |
| :--- | :--- |
| **Core & Reflection** | `print`, `assert`, `len`, `str`, `float`, `int`, `type`, `cli_args`, `time_ms`, `time_unix`, `time_iso`, `sleep_ms`, `arch_info` |
| **Concurrency & JIT** | `spawn`, `await`, `chan_new`, `chan_send`, `chan_recv`, `jit_stats`, `jit_verify_arm64`, `ic_stats`, `gc_collect`, `gc_stats`, `gc_pause_ms` |
| **Tensor & AVX2 SIMD** | `tensor_new`, `tensor_from`, `tensor_dot`, `tensor_matmul`, `cpu_has_avx2` |
| **Embedded SQL** | `sql_open`, `sql_exec` (`CREATE TABLE/INDEX`, `INSERT`, `SELECT`, `INNER JOIN`, `WHERE`, `LIKE`, `GROUP BY`, `ORDER BY`, `LIMIT`, `COUNT/SUM/AVG/MIN/MAX`, `BEGIN/COMMIT/ROLLBACK`), `sql_save` |
| **Crash-Safe WAL & KV** | `wal_open`, `wal_set`, `wal_get`, `wal_del`, `wal_begin`, `wal_commit`, `wal_rollback`, `wal_checkpoint`, `wal_stats`, `wal_close`, `kv_open`, `kv_set`, `kv_get`, `kv_del`, `kv_save` |
| **Networking & Web** | `http_serve_async` (non-blocking Event-Loop HTTP/1.1 Keep-Alive), `http_serve`, `http_get`, `ws_serve`, `ws_exchange`, `tcp_connect`, `tcp_send`, `tcp_recv`, `tcp_close` |
| **Security & Crypto** | `crypto_encrypt`, `crypto_decrypt` (RFC-8439 ChaCha20+HMAC AEAD), `hmac_sha256`, `sha256`, `jwt_sign`, `jwt_verify`, `crypto_random_hex`, `uuid_v4` |
| **Compression & Data** | `compress_bytes`, `decompress_bytes`, `compress_str`, `decompress_str` (LZSS), `json_parse`, `json_stringify`, `csv_parse`, `csv_stringify`, `b64_enc`, `b64_dec` |
| **UTF-8, Strings & Regex** | `utf8_valid`, `utf8_len`, `utf8_chars`, `utf8_at`, `utf8_slice`, `str_sub`, `str_contains`, `str_starts_with`, `regex_match`, `regex_find` (`{n,m}` quantifiers) |
| **OS, FS, Paths & Math** | `read_file`, `write_file`, `bytes_new`, `bytes_read_file`, `bytes_write_file`, `bytes_to_str`, `fs_exists`, `fs_mkdir`, `fs_remove`, `fs_list`, `exec_capture`, `env_get`, `env_set`, `cwd`, `path_join`, `path_base`, `path_dir`, `path_ext`, `math_*` |
| **Window, 2D/3D & WebGPU** | `win_open`, `win_clear`, `win_pixel`, `win_get_pixel`, `win_rect`, `win_line`, `win_circle`, `win_present`, `win_poll`, `win_key`, `win_mouse`, `win_save_bmp`, `win_close`, `gpu_export_webgpu` |
| **Modules & Native C-FFI** | `module_load`, `ffi_open_lib`, `ffi_invoke` (auto-generated via `nexus bindgen`) |