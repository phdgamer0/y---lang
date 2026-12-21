// Standard-library modules written in y-- (src/stdymm/*.ymm, embedded into libylang_core at build time).
// `import Deque from Collections` and `Collections.Deque[int]()` are rewritten, at token level, into an import of
// the embedded strict module (written once to a cache folder so every reader of `import "file.ymm"` finds it).
#pragma once
#include <string>
#include <vector>

struct Token;
// set by `ymm -t` / `--emit-cpp`: the strict types bitset[N] and ordered_map[K, V] are native there, so the classes the VM runs them on (NativeBitSet, NativeOrderedMap) are not imported
inline bool g_stdNativeContainers = false;
// the path of an embedded module file ("deque.ymm"), written to the cache folder on first use; "" when there is none
std::string stdYmmFile(const std::string &file);
// rewrites `import X from Collections`, `Collections.X` ... for the classes the embedded modules provide
void rewriteStdImports(std::vector<Token> &tokens);
