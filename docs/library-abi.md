# Native library ABI stamp

A native library (`liby-<name>.so`, `.dylib`, `y-<name>.dll`) is compiled against `include/ylang/*.hpp` and shares
objects with ymm (`Value`, `ClassObject`, `InstanceObject`, `FunctionObject`, ...). A library built before a layout
change (for example the `fieldOrder` added to `ClassObject`) crashes in ymm (`free(): invalid pointer`).

Every translation unit that includes `objects.hpp` (so every library) defines the exported symbol
`ylang_abi_stamp` (`include/ylang/abi.hpp`): `YLANG_ABI_VERSION` plus `sizeof` of `Value`, `ClassObject`,
`InstanceObject`, `FunctionObject` and `Interpreter` (the kit's `Caller` owns one). `Interpreter::resolveImport` compares it with its own stamp after `dlopen` and
before `YlangLoadModule`. A library without the symbol, or with another stamp, gives an `ImportError` that names the
library and its path and says to rebuild it.

* The sizes catch the usual layout changes by themselves.
* Bump `YLANG_ABI_VERSION` by hand for what the sizes cannot see: a member moved or retyped without a size change, a
  virtual added or reordered, an opcode renumbered, a signature changed in a header libraries use.
* Rebuild every library after a bump: `libtest.sh <library folder> <y---lang folder>` (y-lib-kit), or `yenv install <Name>`.

## Version 5: Interpreter
`Interpreter` lost the fields of the removed tree-walking evaluator. The kit's `Caller` frees one inside the library, so a library built before the
change crashed at exit (`free(): invalid pointer`). The stamp now has the size of `Interpreter` too. Rebuild a library; its source does not change.

## Version 4 (D213): smaller heap objects
`HeapObject` has no `name` field any more: every string, list, dict and object is 32 bytes smaller. Only `FunctionObject` has a name of its own.
`ClassObject` caches its constructor (`findCtor()`). A library has to be rebuilt; its source changes only if it read `name` of a plain heap object.

## Version 3 (N2, D197): per-thread VM state

`g_hot`, `g_taskCtx` and the copy flags (`g_cloneDunders`, `g_transferCopy`, `g_shareInstances`) are `thread_local` (not on MSVC) and `g_envShape` / `g_classEpoch` are atomics, because a native program can run several workers: every `HeapObject` is linked into the collector list of the thread that makes it. A library built against version 2 headers refers to those as plain data symbols and is refused by the stamp; rebuild it.

Rules for library authors when the host is a multi-worker native program (`docs/concurrency-workers.md`, section 17):
* Every call from y-- into a library runs under ONE bridge lock. Library code needs no locking of its own against other y-- calls; it must not keep state in thread-local storage between calls (different calls on one object may come from different worker threads).
* A library that waits (accept, read, sleep) must wait through `concWaitFd` / `concWaitFdFor` (the wait hook): the hook gives the lock back for the whole wait. A library that blocks in a plain `poll` / `read` holds the lock and stalls every other library call of the program (not the program's own y-- tasks).
* A callback into y-- code (a native function value handed to the library) runs with the lock released; it may call the library again.
* **A library that serves clients (D210, `ylang/conc.hpp`).** `concSpawn(std::function<void()> body)` starts a detached task whose body is plain C++ (one per accepted connection): in the VM it is a task of the program's scheduler, in a native program a task on any worker (`ys::spawn_detached`). The body runs WITHOUT the bridge lock, so parsing, TLS and socket work of many connections run in parallel on all workers and wait through `concWaitFdFor`. Whatever touches a `Value` (making one, reading one, calling a y-- function with `callY`, freeing one) must be inside a `ConcBridgeGuard g;` scope (RAII; `concBridgeLock()` / `concBridgeUnlock()` are the raw calls; no-ops in the VM, which has one worker). Keep guard scopes short: a guard must not be held across a wait. Values are made, read and freed by the task that uses them; hand data to another task as plain C++ (strings, structs), not as Values (`bytes`, `Path` and library objects that move between tasks make a native program run on ONE worker). A detached body ends with a `CancelledError` at the end of the program: catch `...` at the top, free what it owns, rethrow nothing. Every spawned task takes a stack slot (64 to 72 KB), so a server must limit its connections. The HTTP library (`y-lib-httplib`) is the reference user.
* A library object must stay with the task that made it (it is pinned by use, not by the runtime): sharing one instance between two workers is not supported.
