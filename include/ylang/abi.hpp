// ABI stamp of the core headers. A native library (liby-*.so) is compiled against include/ylang/*.hpp and shares
// objects with ymm (Value, ClassObject, InstanceObject, FunctionObject ...). When one of those layouts changes, a
// library built before the change crashes (free(): invalid pointer, wrong field offsets). Every library built with
// these headers carries the stamp below (the symbol `ylang_abi_stamp`); ymm compares it when it loads the library
// and refuses a mismatch with a message that names the library and says to rebuild it.
//
// Bump YLANG_ABI_VERSION by hand when you change what a library can see: a field or virtual added to or removed
// from a core object, an opcode renumbered, a function signature in the headers. The sizes in the stamp catch the
// usual layout changes by themselves; the number covers the rest. See docs/library-abi.md.
#ifndef YLANG_ABI_HPP
#define YLANG_ABI_HPP

#ifdef _MSC_VER
#include "msvc_compat.hpp" // like the other public headers (the export macro below has its own _WIN32 branch)
#endif

#define YLANG_ABI_VERSION 5u // 5: Interpreter lost the fields of the tree-walking evaluator, the stamp has its size. 4: HeapObject has no name field (32 bytes less per heap object, D213). 3: g_hot / g_taskCtx / the copy flags are thread_local (not MSVC), g_envShape / g_classEpoch are atomics (N2, D197). 2: the collector list and the recursion guards live in TaskCtx (taskCtx()), not in inline globals

#if defined(_WIN32)
#define YLANG_ABI_EXPORT __declspec(dllexport)
#else
#define YLANG_ABI_EXPORT __attribute__((visibility("default"), used))
#endif

struct YlangAbiStamp {
	unsigned version;
	unsigned sizeofValue, sizeofClassObject, sizeofInstanceObject, sizeofFunctionObject;
	unsigned sizeofInterpreter; // since version 5: compare `version` first, an older stamp ends before it
};
#endif // YLANG_ABI_HPP
