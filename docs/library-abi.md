# Native library ABI stamp

A native library (`liby-<name>.so`, `.dylib`, `y-<name>.dll`) is compiled against `include/ylang/*.hpp` and shares
objects with ymm (`Value`, `ClassObject`, `InstanceObject`, `FunctionObject`, ...). A library built before a layout
change (for example the `fieldOrder` added to `ClassObject`) crashes in ymm (`free(): invalid pointer`).

Every translation unit that includes `objects.hpp` (so every library) defines the exported symbol
`ylang_abi_stamp` (`include/ylang/abi.hpp`): `YLANG_ABI_VERSION` plus `sizeof` of `Value`, `ClassObject`,
`InstanceObject` and `FunctionObject`. `Interpreter::resolveImport` compares it with its own stamp after `dlopen` and
before `YlangLoadModule`. A library without the symbol, or with another stamp, gives an `ImportError` that names the
library and its path and says to rebuild it.

* The sizes catch the usual layout changes by themselves.
* Bump `YLANG_ABI_VERSION` by hand for what the sizes cannot see: a member moved or retyped without a size change, a
  virtual added or reordered, an opcode renumbered, a signature changed in a header libraries use.
* Rebuild every library after a bump: `libtest.sh <library folder> <y---lang folder>` (y-lib-kit), or `yenv install <Name>`.

## Version 3 (N2, D197): per-thread VM state

`g_hot`, `g_taskCtx` and the copy flags (`g_cloneDunders`, `g_transferCopy`, `g_shareInstances`) are `thread_local` (not on MSVC) and `g_envShape` / `g_classEpoch` are atomics, because a native program can run several workers: every `HeapObject` is linked into the collector list of the thread that makes it. A library built against version 2 headers refers to those as plain data symbols and is refused by the stamp; rebuild it.

Rules for library authors when the host is a multi-worker native program (`docs/concurrency-workers.md`, section 17):
* Every call from y-- into a library runs under ONE bridge lock. Library code needs no locking of its own against other y-- calls; it must not keep state in thread-local storage between calls (a task may resume on... the same worker, but different calls of one object may come from different workers).
* A library that waits (accept, read, sleep) must wait through `concWaitFd` / `concWaitFdFor` (the wait hook): the hook gives the lock back for the whole wait. A library that blocks in a plain `poll` / `read` holds the lock and stalls every other library call of the program (not the program's own y-- tasks).
* A callback into y-- code (a native function value handed to the library) runs with the lock released; it may call the library again.
* A library object must stay with the task that made it (it is pinned by use, not by the runtime): sharing one instance between two workers is not supported.
