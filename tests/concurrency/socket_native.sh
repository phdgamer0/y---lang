#!/usr/bin/env bash
# A library call parks a native task (Concurrency 1.5): tests/concurrency/lib/socket_echo.ymm (an echo server task, client tasks, a ticker) runs in the VM and as a native
# program (`ymm -t`) against the Socket library built here from the y-lib-httplib checkout; the output must be the same.
# usage: tests/concurrency/socket_native.sh [path/to/ymm]      env: YLIB_HTTPLIB=<checkout of y-lib-httplib> (default: ../y-lib-httplib next to the y--- checkout)
# Skipped (exit 0) without the checkout, OpenSSL headers or on a platform without native tasks.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
ymm="${1:-$root/build/release/ymm}"
[ -x "$ymm" ] || { echo "ymm binary not found: $ymm"; exit 1; }
ymm="$(cd "$(dirname "$ymm")" && pwd)/$(basename "$ymm")"
lib="${YLIB_HTTPLIB:-$root/../y-lib-httplib}"
[ -f "$lib/sockets.cpp" ] || { echo "SKIP socket_native: no y-lib-httplib checkout (set YLIB_HTTPLIB)"; exit 0; }
[ "$(uname -s)-$(uname -m)" = Linux-x86_64 ] || { echo "SKIP socket_native: native tasks need Linux x86-64"; exit 0; }
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
kit="${YLIB_KIT:-$lib/../y-lib-kit}"
cmake -S "$lib" -B "$work/b" -DYLANG_DIR="$root" -DYLIB_KIT_DIR="$kit" -DCMAKE_BUILD_TYPE=Release >"$work/cfg.log" 2>&1 || { echo "SKIP socket_native: cannot configure the library (see OpenSSL)"; exit 0; }
cmake --build "$work/b" --target y-socket --parallel 2 >"$work/build.log" 2>&1 || { echo "FAIL socket_native: the library does not build"; tail -5 "$work/build.log"; exit 1; }
mkdir "$work/run" && cp "$work/b/liby-socket.so" "$lib/docs/socket.json" "$here/lib/socket_echo.ymm" "$work/run/" && cp "$lib/docs/socket.json" "$work/run/Socket.json"
cd "$work/run" || exit 1
norm() { grep -v '^Program finished'; }
vm="$(timeout 60 "$ymm" socket_echo.ymm </dev/null 2>&1 | norm)"
if ! timeout 300 "$ymm" -t -o prog socket_echo.ymm >build.out 2>&1; then echo "FAIL socket_native: ymm -t refused it"; tail -5 build.out; exit 1; fi
nat="$(timeout 60 ./prog </dev/null 2>&1 | norm)"
want='["echo:hello 0", "echo:hello 1", "echo:hello 2", "echo:hello 3"]
ticked while the sockets waited: true'
if [ "$vm" = "$want" ] && [ "$nat" = "$want" ]; then echo "socket_native: ok (VM and native print the same, the ticker ran while the sockets waited)"; exit 0; fi
echo "FAIL socket_native"; echo "--- VM"; printf '%s\n' "$vm"; echo "--- native"; printf '%s\n' "$nat"; exit 1
