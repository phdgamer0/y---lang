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

## Windows

A DLL is linked only when every function and variable it uses is known, and an inline variable of a header is one copy per DLL. So a library cannot bind to ymm's functions and
variables the way a `.so` does when it is loaded. Instead `ymm.exe`, and every program made with `ymm -t`, export one function, `ylang_host()`. It returns a table (`struct YlangHost`,
`include/ylang/library_host.hpp`; `ymm.exe` built by cl or by MinGW) with pointers to the shared variables (`g_hot`, `g_envShape`, `builtinEnv`, ...) and to the few functions that live in ymm
(`valueToString`, `Env::set`, `VM::run`, `concWaitFdFor`, ...). A library built with `YLANG_LIBRARY` defined reads its shared variables through references into the table and calls those
functions through small inline forwarders. The DLL is linked against nothing of ymm. On Linux and macOS nothing of this is used (`-DYLANG_HOST_TABLE` turns it on for tests).

What a library author does:

* Define `YLANG_LIBRARY` before the first ymm header, or include the kit's `ymmlib.hpp`, which does it.
* Compile with `cl` and these options (`yenv` and `libtest.sh` pass them): `/DYLANG_LIBRARY /DNOMINMAX /DWIN32_LEAN_AND_MEAN /utf-8 /bigobj /Zc:__cplusplus`. The library file is `y-<name>.dll`.
  It must use the C runtime as a DLL (`/MD`, the default of CMake) like ymm: with its own copy (`/MT`, the default of `cl -LD`) its `printf` has another buffer and the lines come out in another order.
  With g++ of MinGW (MSYS2) the table is used in the same way: `-shared -DYLANG_LIBRARY -DNOMINMAX -DWIN32_LEAN_AND_MEAN`.
* Build the library with the compiler that built ymm (`yenv` brings and updates one compiler for both). A library of the other compiler has other object sizes (cl and MinGW differ in
  `ClassObject`, `InstanceObject`, `FunctionObject` and `Interpreter`: 512/160/440/80 against 472/152/432/72 bytes), and the ABI stamp refuses it with a message that says so.
* The table holds what inline code of the headers needs from ymm (so `dictSlot`, `setAdd`, big integer arithmetic, `deepCopy`, `lessValue`, `VM::markObject` and the copy flags work) and the functions a library can
  sensibly call: `deepCopy`, `shallowCopy`, `applyCopy`, `defaultOf`, `printValue`, `callNested`, `Interpreter::callFunction`, `builtinClass`, `classIsA`, `errorInstance`, `Value::Fixed`, `Value::FixedFloat`,
  `Value::Range`, `Value::Instance`, the `BigIntObject` operators, `bigIntToString`, `Env::get`, `Env::set`, `Env::declare` and `Env::assign`, `makeError`, `printWarning` (a program made with `ymm -t` always prints the warning, `catch Warning` does not see it there), `rangeLength`, and the `conc*` functions for waiting and tasks. The functions that only ymm itself or a native program uses are not declared
  for a library at all (the compiler, `concPreempt`, `concTransferOut`, `concFileOp`, the allocator `slab.hpp`, `lib_typed.hpp`, `stdlib_args.hpp`, the constructors of the reference objects): a library that uses one stops at
  compile time. Every other function that is declared in a header and defined in a `.cpp` of ymm (the `register*` functions of `Interpreter`, `VM::gc_collect`, `orderedFields`, `valueFitsType`, `fixedArith`, ...) is neither:
  a library that calls one links on Linux and macOS and fails on Windows with an unresolved external. The fix is a new member of the table at its end (`library_host.hpp`, `src/interpreter.cpp`) and an inline forwarder.
* `tests/strict/libs/run.sh` finds the holes of the first kind by itself: it compiles `tests/strict/libs/hosttable.cpp` (every header for libraries) with `-DYLANG_HOST_TABLE -fkeep-inline-functions` and links it with
  `-shared -Wl,-z,defs`. A name of ymm that is left unresolved is a function or variable that a header needs and the table does not give.
* The headers of ymm do not include `windows.h` into a library; include it yourself where you need it.

Rules for the table (it is part of the ABI): new members only at the end, never change or reorder a member. The first member is the size of the table. A library
that needs a longer table than the ymm that loads it stops while it is loaded, with the message "was built for a newer ymm: run `yenv update`", before it reads past the end. A library built
for a shorter table works with a newer ymm. A change that adds a member does not need a new `YLANG_ABI_VERSION`; a change to a member that exists does.

A DLL that exists but does not load (usually another DLL that it needs is missing) is reported with the text of Windows and its error number. The DLLs that lie next to the library are found.
`ymm -t --static` is not available on Windows.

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
