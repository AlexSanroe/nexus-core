# Module `interop.nxd`

NEXUS Standard Library: std/interop -- Polyglot Ecosystem Bridges (Python, Node.js, Native C & Shared Libraries)

## Functions

| Signature | Description |
| :--- | :--- |
| `py_cmd()` | Detect an available Python executable name on this host |
| `py_available()` | Returns true if a Python interpreter is available on PATH |
| `py_run(py_code, input_data)` | Execute Python code with a JSON input payload (exposed as `data`) and read back `result` |
| `node_available()` | Returns true if Node.js is available on PATH |
| `node_run(js_code, input_data)` | Execute JavaScript code in Node.js with `data` and `require`; return value becomes `result` |
| `c_compiler()` | Detect a native C compiler (gcc or cc) on PATH |
| `c_available()` | Returns true if a native C compiler is available |
| `c_run(c_source)` | Compile and run native C source code on the fly and capture its stdout |
| `default_libc()` | Return the standard C library filename for the current OS |
| `open_shared_lib(path)` | Open a native shared library (.dll / .so / .dylib) via NEXUS FFI |

