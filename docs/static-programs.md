# Programs without a y-- installation (`ymm -t --static`, `yenv export`)

`ymm -t` makes an executable that loads `libylang_core` and the imported libraries from the installation, so it runs on the machine that built it.
`ymm -t --static prog.ymm` (in a project: `yenv export`) links the core and the libraries into the program.

| The program uses | Result on Linux |
|---|---|
| built-in modules, `httplib`, `json`, `crypto`, `qrgen` | no shared library at all: runs on any Linux of the same processor type |
| `Events`, `extern` blocks, any other library | core and libraries inside, system libraries (X11, libffi, glibc) are not; ymm prints what the target machine needs |

macOS: always the second row. Windows: not available yet.

## How it works

`src/yrun.cpp` writes the C++ as for `-t` and runs `cmake/static_app.cmake`, which

1. finds the used modules (each is a string literal in the C++) and the libraries in `~/.yenv/src` whose `ylib.json` provides them,
2. builds `libylang_core.a` once, without X11 and libffi when the program needs neither,
3. builds static zlib and OpenSSL once from pinned, checksummed releases when a library uses OpenSSL,
4. configures `cmake/static_app/CMakeLists.txt`, which compiles the libraries as static ones. Every library has the entry point `YlangLoadModule`; there it becomes
   `YlangLoadModule_<target>`, and a generated file registers it with `Interpreter::addStaticModule`.

Everything is kept in `<build folder>/static`: the first build takes minutes, later ones seconds.

A static program never loads a library from the machine it runs on. A library that loads nothing at run time can say `"static": "full"` in its `ylib.json`
to allow programs without any shared library.

## Limits

- A program that imports `.ymm` files must be compiled by the strict native backend (`#mode=strict`, nothing refused). The old backend loads modules from their source
  files at run time, so ymm refuses such a program with `--static` and names the module.
- HTTPS uses the certificate authorities in `/etc/ssl` of the target machine; `SSL_CERT_FILE` names another file.
- With shared system libraries the target needs a glibc at least as new as the build machine's.
- OpenSSL fixes reach a program only when it is built again.

Test: `tests/static_app/run.sh` (not part of `tests/run.sh`: the first run compiles the core).
