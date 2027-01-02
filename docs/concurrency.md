# Concurrency (VM): what works now

Status 2026-12-20, phase 3 (typing, I/O, errors, bytecode) on top of phase 2 of `docs/concurrency-proposal.md`, plus the 1.1 API features (`RwLock`, `cancel_after`, priorities, `Task.each/map/fold`, `Thread.start`; section "Concurrency 1.1 API" below) at one worker. Tasks run in the VM on ONE worker thread; a task is a coroutine with its
own call stack and its own value stack. There is no second OS thread in the VM (a thread, even an idle one, would make every `shared_ptr`
count atomic: +15-42% on object-heavy programs). Native builds (`ymm -t`) of a `#mode=strict` file run tasks natively on Linux and macOS (see "Native tasks"); on Windows, and for a file that is not strict, a native build refuses them.
The 40 programs in `tests/concurrency/` (35 spec programs, `state_guards`, 4 more for the runtime) all pass.

count atomic: +15-42% on object-heavy programs). Native builds (`ymm -t`) refuse programs that use any of this (see "Not yet").
The programs in `tests/concurrency/` all pass.

## Starting tasks

```
define function fib(n: int) -> int: { ... }
let a = spawn fib(30)                    ~ a function call: the arguments are copied for the task
let b = spawn<<data, @const config, @hits>>: {   ~ a body with a capture list
   hits.add(1)
   return length(data) + config.port
}
println(a.join() + b.join())            ~ join waits and returns the result, or raises the task's own error
```

* `spawn` queues the task and the parent runs on. A task starts when its parent blocks (join, recv, send, sleep, `yield()`, lock, select)
  or ends its scope, or when the parent has run `--task-budget` loop turns (default 10,000: loops and calls count down; this runs only
  while another task is ready). Ready tasks run in FIFO order.
* **Scope exit joins.** The handle `spawn` returns is an object: when its last reference dies (the scope ends) the task is joined. No task
  outlives the scope that started it. A task that failed and was never joined raises its error there; several failures raise one
  `AggregateError` (`e.errors`, in spawn order). A scope that exits by an error cancels its running tasks first (their cancellations are not
  entries) and the errors of tasks that failed meanwhile join the scope's error in one `AggregateError`: the scope's own error first, then the tasks in spawn order
  (no task error: the error passes unchanged). `return`, `break` and `continue` that leave a scope with unjoined tasks cancel them, then join them (in a
  program that contains `spawn`; the compiler marks those exits with `OP_BREAK`/`OP_CONTINUE`); a scope that ends normally joins without cancelling. At the end of the program every task still alive is joined.
  The error is raised where the scope ends, before the next statement (the last pop of a scope is `OP_POP_CHECK` in a program that spawns). For the body of a `try` that is inside the `try`: its own `catch`
  takes the error, also when the body was left by `return`, `break` or `continue`. A scope always waits for its tasks, also when the task that owns the scope is cancelled meanwhile (it cancels them then).
* Capture rules: `x` / `$x` the task gets its own deep copy (`__copy__` runs once, in the parent; a value nothing else holds is moved);
  `@const x` shares a `let const` value (hook-free graphs only); `@x` only for `Channel`, `Mutex`, `Atomic`, `Task`; any other `@x` is
  `TransferError`. A task cannot return a reference, a FileStream cannot cross (open the file in the task), a closure with an `@` capture
  cannot cross (a named function and a by-value closure can). The same rules apply to arguments of `spawn f(x)`, to `Channel.send`, to results.
* A tuple with flat lists that only travels through channels (`work.send((i, part))`, `for const m in work`, `m[1]`, `let i, part = work.recv()`) is a C++ tuple (`computeMessageTuples`); used in any other way it is a value of the VM, and a program that sends one keeps its tasks on one worker (30 Dec 2026).
* `spawn f(x)` runs `__copy__` of `x` once, in the parent: the task owns that copy alone, so binding it to the parameter copies nothing (30 Dec 2026).
* `Task`: `join()`, `done()`, `cancel()`, `cancelled()`, fields `id`, `name` (`task 1`, ...); `current_task()` returns a non-owning handle.
  `join()` of a cancelled task returns `None`; in a strict file it raises `TaskFailedError` when the task has a result type (`Task[int]`: there is no int to give; a `-> None` task just ends). A joiner that is itself cancelled gets `CancelledError`; `join()` twice returns a
  copy of the result again.
* A task has a 64 KB value stack (`--task-stack=BYTES`): runaway recursion inside a task is `RecursionError` and the program goes on.
  Each task also has a 1 MB C stack (virtual memory, committed on use); natives that call back into the VM may nest 24 deep inside a task.
  In a native build of a program that is not strict, the functions that a library calls in a task (a handler of `Http`) run on this C stack: recursion there ends in a
  `RecursionError` when it is nearly used up, after some thousand calls (the VM: 20,000).

## Channels, select

```
let jobs = Channel[int](8)               ~ capacity 8; Channel[int]() has capacity 0: a send waits for a receiver
jobs.send(3)   jobs.send(3, timeout: 0.5)   x = jobs.recv()   jobs.recv(timeout: 1.0)
jobs.try_send(v) -> bool    jobs.try_recv()    jobs.close()    jobs.is_closed()    jobs.len()    jobs.capacity()
for const v in jobs do: { ... }          ~ ends when the channel is closed and empty
select: {
   when jobs.recv() as job: { handle(job) }
   when results.send(done): { count = count + 1 }
   after 2.5: { println("idle") }        ~ or: else: { ... }   (never waits; cannot be combined with after)
}
```
`recv` on a closed and empty channel and `send` on a closed one raise `ClosedError`; a timeout raises `TimeoutError`. The channels and the values to
send of a `select` are evaluated once, in text order; if several cases are ready one is chosen at random (seeded under `--deterministic`); the
value of a send case is copied only when its case is chosen. `Channel[T]` enforces `T` at run time: a send (`send`, `try_send`, a `select` send case) of a value that does not fit raises `TypeError` in the sender, an `int` sent on a `Channel[float]` arrives as a float (an object is checked, not copied: a send still copies once).

## Mutex and Atomic

```
let m = Mutex[int](0)
let n = m.lock()        ~ the guard is a reference to the value; it unlocks when the scope ends (no `let @n`: `let n = m.lock()`)
n = n + 1
let a = Atomic[int8](120)                a.load() a.store(v) a.add(5) a.sub(1) a.exchange(v) a.compare_exchange(old, new)
a.wrapping_add(10) a.wrapping_sub(10)    a.fetch_add(1) a.fetch_sub(1)     ~ add and sub raise OverflowError, wrapping_* wrap
```
`Atomic[T]`: `int`, `int8` .. `uint64`, `bool`. Locks are handed to the first waiter (no barging). Waiting for a lock that a task holds
who waits for you is `DeadlockError`.

## Time, cancellation, errors

`sleep(seconds)`, `yield()`. In a task use `sleep(seconds)`: `Time.Sleep(ms)` stops the whole thread and with it every other task of that thread; the task gives its turn away only afterwards, at its next loop turn. `t.cancel()` cancels the task and the tasks it started: the task gets `CancelledError` at its next wait or loop
turn, again at every later wait (sticky). A wait is `sleep`, `yield`, `join`, `send`, `recv`, `try_send`, `try_recv`, `select`, `lock`, `read` or `write`, also when it would go through at once. `CancelledError` is not an `Error`: `catch Error` does not see it; `finally` and `catch CancelledError`
do. While a `finally` or a `catch CancelledError` body or a `__destruct__` runs, waits are not cancelled (cleanup may block), at most 5 s (`--cleanup-grace=S`), counted from the cancellation or, when that came
before, from the start of the cleanup; then the wait raises `CancelledError` ("cleanup did not finish within 5 s"). A cancellation that comes during the cleanup is raised at the next wait or loop turn after it.
A `finally` that leaves by `return`, `break` or an error ends the cleanup too. In the cleanup of a cancelled task `join()` of a task that was cancelled with it gives `None` and the cleanup goes on (strict files: `TaskFailedError` when that task has a result type, as everywhere).
New errors: `TransferError`, `ClosedError`, `DeadlockError`, `TaskFailedError` (the task's error could not cross, or a strict file joined a cancelled task that has a result type), `AggregateError`, `CancelledError`, `DeadlineError`
(`ymm explain NAME`). Deadlock: a join or lock cycle is raised in the task that would close it; if every task is blocked and no timer is pending,
`DeadlockError` is raised in the main task listing every blocked task. A pending `sleep` is never a deadlock.

## Concurrency 1.1 API (one worker)

These features are the API of concurrency 1.1 (`docs/concurrency-1.1-design.md`, section 4), built and tested at one worker: semantics and ordering are the final
ones, there is still no second OS thread in the VM (owner decision 2026-12-20: the VM stays single worker). Strict files build them natively since 1.2 (section "Concurrency 1.2"); a file that is not strict is refused by `ymm -t` ("VM-only").

```
let rw = RwLock[dict[str, int]]({})
let r = rw.read()            ~ a read guard: a const view, many readers at once, unlocks at scope end
let w = rw.write()           ~ the write guard: one writer, nobody else; w["k"] = 1
rw.try_read()   rw.try_write()           ~ the guard, or None when the lock is not free
```
* Writer preference: a reader that arrives while a writer waits queues behind it, even if other readers hold the lock; locks are handed to the waiters in order
  (a run of readers at the front enters together). No upgrade or downgrade: `write()` while the task holds a `read()` guard is `DeadlockError` ("use write() from the
  start"), `read()` while it holds the write guard too. A deadlock cycle through RwLocks and Mutexes and joins is found like before (the reader set is searched).
  A read guard is `@const`: a write through it is `ConstError` (and the strict S-code `read-guard-write`, S0057). `@rw` is the capture, as for `Mutex`.

```
t.cancel_after(2.5)          ~ seconds; the task gets DeadlineError after 2.5 s; 0 or None clears; negative or NaN is ValueError
t.timed_out()                ~ true when the deadline fired
```
* A deadline does what `t.cancel()` does (sticky, children cancelled, cleanup grace) but the error is a `DeadlineError`, a subclass of `CancelledError`: `catch CancelledError` sees both,
  `catch DeadlineError` only deadlines, `catch Error` neither. It is on the task's clock (virtual under `--deterministic`); a task that ends first drops it; a pending deadline
  counts as a pending timer (a task that waits for ever with a deadline is not a deadlock). **Name:** the 1.1 design called the error `TimeoutError`, but `TimeoutError` already exists
  and Channel timeouts raise it (an ordinary `Error` that must keep working), so the new one is `DeadlineError` (`ymm explain DeadlineError`).

```
let a = spawn work(5) at low            ~ levels: low, normal (the default), high
let b = spawn<<@log>> at high: { ... }
```
* A child starts at its parent's base level. The level orders *runnable* tasks only (high before normal before low; every 61st decision takes from the lowest non-empty queue, so nothing starves);
  it never interrupts the running task except at its normal budget turn. `yield()` of a normal task does not give the worker to a low one.
* Priority inheritance on `Mutex`, `RwLock` (the writer, and the readers while a writer waits), `join` and the scope-exit join: a task that waits for a holder lifts it to its own level for as long as it waits (transitive: a chain of
  waits lifts the whole chain; lowered again when the wait ends by hand-off, timeout or cancel). Channels have no holder: no inheritance (documented limit). Under `--deterministic` the seeded pick is among the highest runnable level.
  Programs that never use `at` pay nothing for it.

```
let squares = Task.map(items, define lambda function<<>>(x: int) -> int: { return x * x })      ~ list in index order
Task.each(items, define lambda function<<@hits>>(x: int): { hits.add(x) })
let total = Task.fold(items, 0, define lambda function<<>>(acc: int, x: int) -> int: { return acc + x },
                                define lambda function<<>>(a: int, b: int) -> int: { return a + b })
```
* A blocking call in the calling task (at one worker: a plain loop, no task is created). `items` is a list or tuple: a `let const` one or one of scalars is used as it is, anything else is deep-copied once
  (a `TransferError` for what cannot cross); every element reaches the function as a read-only value (writing to it is `ConstError`). The function is checked like a task's: a closure with an `@` capture of a local is `TransferError`
  (a sync object or `@const` of a frozen value is fine). A failing element stops the loop and its error is raised. `map` and `fold` results are transferred like a task result. `fold`: `init` is applied exactly once, so any `init` gives the same result on the VM and natively (before Fixes 15 every chunk started from `init`: 136 on one worker, 536 on four). The combine
  function must be associative and agree with the fold function (`combine(f(init, a), f(b, c)) === f(f(f(init, a), b), c)` for the element type). Natively (1.4) every chunk is folded from `init` and the partial results are combined in order, which gives the VM's result when `combine(init, init) === init` (`0` for a sum, `1` for a product, `""` for text); the runtime checks that once and runs the plain loop (same result, no speedup) for any other `init`, and for a float accumulator (re-association changes the rounding). Before 1.4 a chunk after the first started from its first element, which gave a wrong sum for a fold function like `acc + g(x)`. With one worker the combine function is not called.

```
let t = Thread.start(worker_main, config)      ~ a function call: the arguments are transferred like spawn's
let t2 = Thread.start<<@const table, jobs>>: { ... }
println(t.join())
```
* In the VM `Thread.start` is a task on the one worker with the class `Thread` (`t.name` is `thread N`): same API as `Task` (`join done cancel cancelled cancel_after timed_out`), same transfer rules, joined at scope exit.
  Natively (`ymm -t`) it is a real OS thread of its own (Concurrency 1.4, section "Native workers"): it runs beside the pool, a long C call or an OS sleep in it blocks only that thread, and it sends, receives, locks and joins like a task.
  FFI affinity: an `extern` block that runs in a `Thread.start` thread (or in a task that thread spawned) binds its functions to that thread; calling one from another thread raises `ThreadAffinityError` (a child of `FFIError`, `ymm explain ThreadAffinityError`, E0076). The thread names in the message count every `Thread.start` and `spawn` of the run in start order (`thread 1`, `task 2`, ...: the names the traces of failed tasks use); two `extern` blocks with the same text bind the same declaration, so the message lists every thread that ran one ("opened in thread 1 and thread 6").
  The VM checks it, with the thread identity of the task (a thread's task and the tasks it spawns share it); natively `extern` blocks are top level and bound at program start, so nothing there can be pinned. See `docs/ffi.md`.

Strict files: `RwLock[T]` (`read()`, `write()` give `T`; `try_read()`, `try_write()` give `T | None`), `Thread[R]`, `t.cancel_after(num | None)`, `t.timed_out()`, `spawn f(x) at high`,
`Task.map` gives `list[R]`, `Task.fold` gives its accumulator type, `Thread.start(f, x)` gives `Thread[R]`; a write through a read guard is S0057 `read-guard-write`.
Lambdas given to `Task.each/map/fold` go through the same capture checks as `spawn<<>>` (S0048). The "items is deeply copied" note is the warning W0049 (Concurrency 1.3).

### Read paths and hidden mutation (audit for several workers)

A `RwLock` read guard may be used by several workers at once, so reading a value must not write to it. Audit of the VM runtime (2026-12-20); one worker makes all of it harmless today:

| path | what a read writes | status |
|---|---|---|
| `ClassObject::hasCopyHook` / `hasDestructor` | lazy answer cached in the class (`copyState`, `destructState`), first set to 0 then to 1 | fixed: relaxed atomics, stored once with the final answer |
| `StringObject`, `ListObject`, `TupleObject`, `SetObject`, `DictObject` | no lazy hash, length or iteration state (`gen` changes only when elements are removed) | clean |
| `Value` copies | reference count of the element object (`std::shared_ptr`) | not hidden state of the value, but a write to the shared object: atomic counts are the 1.1 native design (2.6); the VM stays single worker |
| `FunctionObject::cache`, `singleArgCache` (`define cached function`) | the memo table, written by a call | open: needs a lock or per-worker tables; a read guard may call one |
| `OverloadObject::signatureCache` | cache filled by a call | open |
| `Chunk::attrCache`, `globalCache`, quickening (`quickened`, `quickOrig`) | inline caches written by property reads and calls, shared by every task that runs the code | open: per-worker or atomic slots |
| `DictObject::refreshModule` | a module dict refreshes its entry from the module's globals when read | open (module dicts are not usually in a RwLock) |
| `InstanceObject::fields` | `operator[]` on a missing key inserts | clean on the property read (find); the 6 `fields[...]` uses in `vm.cpp` are in the set-property / define-field paths; other native methods not audited, confirm with TSan when workers exist |
| collector: `gc_marked`, `gc_next/prev`, `gcHead` | the collector writes marks; allocation links into one list | stop-the-world at one worker; per-worker lists in a multi-worker design |

Strict backstop: a write through a read guard (assignment, a changing method, `r[i] = v`) is `read-guard-write` (S0057). Calling a cached function from a reader is not refused (the open row above).

## Strict files (`#mode=strict`)

`Task[R]`, `Channel[T]`, `Mutex[T]`, `Atomic[T]` are generic types of the checker (`docs/generics.md`; a bare `Task` / `Channel` means any element type). `spawn f(x)` is a
`Task[R]` with `R` the result of the call (checked like a plain call: generics, overloads, defaults); a `spawn<<>>` block that returns a value has the type of its
`return`s (no `-> T` to write); `t.join()` is `R`; `ch.send(v)` takes a `T` (`timeout: 0.5` is a named argument), `ch.recv()` and `for v in ch` give `T`; the binding of a
`when ch.recv() as x` arm has the channel's `T`; `m.lock()` is `T`; `Atomic[int8]` operations take and give `int8` (a literal gets the kind). `AggregateError` has `errors: list[Error]`.
Errors a program would get as `TransferError` and the checker can prove from static types are compile errors:

| code | kind | when |
|---|---|---|
| S0048 | transfer-reference | `@x` captured by `spawn<<@x>>` or passed to `spawn f(@x)` where x is not a Mutex, Atomic, Channel, Task (or, for `@const x`, not `let const`) |
| S0049 | transfer-file | a FileStream (or a collection of them) captured, passed to a task or sent through a channel |
| S0050 | transfer-closure | a lambda written at the site with an `@` capture of such a value, sent through a channel |

`ymm explain S0048` has the long text. What the checker cannot see (a value of type `any`, a closure held in a variable) is still a run time `TransferError`.

## I/O

`input()` and `FileStream` `read_line` on a pipe or a terminal wait for data without blocking the other tasks (POSIX `poll` on the one worker; when no task is ready the
worker polls its descriptors with the next timer as the timeout). Regular files: see "Concurrency 1.5" (a helper thread does the operation while the task is parked). Sockets: the `Socket` library waits through `concWaitFdFor` (section "Concurrency 1.3"). On Windows only sockets are waited for (`WSAPoll`): `input()` and files block there, as before. Not covered: other `FileStream` reads
on pipes, writes that block on a full pipe, `--deterministic` (the call blocks: the virtual clock
cannot wait for an outside event). The same functions are the hook for libraries: `concWaitFd(fd, forWrite, line, col)` and, with a deadline, `concWaitFdFor(fd, forWrite, timeout, line, col)` in `ylang/conc.hpp`.

## Compiled files

`.ymc` / `.yb` of a program that has `spawn` or closure captures are written as bytecode format 3 (4 with the strict/release flags): every chunk also holds the names of its
closure captures, so `TransferError` texts name them in a compiled program too, and early-exit markers may occur. Other programs stay version 1 / 2, byte for byte. Versions
1 and 2 load as before (capture names show as `?`); an older `ymm` refuses a version 3 or 4 file with a message that says to recompile.

## Determinism

`ymm --deterministic=SEED prog.ymm`: every sync operation (send, recv, lock, atomic op, join, spawn, yield) may hand the worker to another ready task,
chosen by a generator seeded with SEED; `sleep` uses a virtual clock that jumps to the next deadline when every task is blocked (no real
waiting); `select` and each task's `Random` generator are seeded. The same seed gives byte-identical output.
`--deterministic=0..100` runs the program once per seed (a new process each) and prints `seed N failed: <error>` for the first seed that fails.

## Flags

`--deterministic=SEED[..SEED2]`, `--task-stack=BYTES` (default 65536), `--task-budget=N` (default 10000), `--cleanup-grace=SECONDS` (default 5),
`--no-move` (accepted, a no-op: the VM always copies; a move would be unobservable).

## Not yet

* Native builds: a file that is not `#mode=strict`, and any file on a platform without native tasks (Windows today), is refused by `ymm -t` (`spawn`, `select`, `Channel[...]`, `Mutex[...]`, `Atomic[...]`, `RwLock[...]`: "VM-only"). Strict files: see "Native tasks" for what is native and what is still refused.
* I/O that is not in the list above blocks every task (writes that block on a full pipe, `FileStream` reads of a pipe other than `read_line`). Regular-file operations park the task since 1.5.
* More than one worker in the VM (`--workers N` is accepted and the VM still runs one worker, see "Concurrency 1.3"); Windows native tasks run on fibers; the CI job `windows-tasks.yml` checks them. Native programs have several workers, see "Native workers".

## Native tasks

A `#mode=strict` file that uses tasks builds with `ymm -t` on Linux x86-64, Linux arm64 and macOS (one worker; see "Concurrency 1.2" for the backends and what is untested). On Windows, and for a file that is not strict, `ymm -t` keeps refusing with
the VM-only reason. The runtime is `include/ylang/task_rt.hpp` / `src/task_rt.cpp` (stackful tasks, a hand-written context switch, run queue, timers, epoll) with the strict glue
`include/ylang/strict_task.hpp` / `src/strict_task_rt.cpp` (`ys::tk::Task`, `Channel`, `Mutex`, `Atomic`, `Select`); both are part of `libylang_core`, so a native program links them without anything to do.
A program that never mentions `spawn` runs no scheduler tick; one that does gets `ys::tk::tick()` (one decrement and a branch) at every loop turn, and the scheduler counts only while another task could run.

Native: `spawn f(args)` (a named function), `spawn<<caps>>: {}`; `Task[R]` and a bare `Task`; `Channel[T]` (capacity 0 is a rendezvous), `send` / `recv` (`timeout:`), `try_send`, `try_recv`, `close`, `len`, `capacity`, `for v in ch`;
`select` with `recv`, `send`, `after`, `else` (several ready cases: a seeded random pick); `Mutex[T]` (`let n = m.lock()` holds the lock to the end of the scope, a guard in an expression is a copy under the lock),
`Atomic[int | bool | int8 .. uint64]`; `sleep`, `yield`, `current_task().id` / `.name`, `t.id`, `t.name`, `join`, `done`, `cancel`, `cancelled`. The element, result and capture types are everything the VM can transfer by copy that the native backend holds: `int`, `float`, `bool`, `str`, fixed-width numbers, flat and nested lists, objects (user classes, user errors, lists of them),
dicts, sets of int / str, tuples, `T | None`, and since N10 `bytes`, `int | float`, unions of scalars / objects / tuples / flat lists, vectors and every value the native backend holds as a VM object (`Path`, `Permission`, library objects: copied by `ys::xfer_v`, the VM's own `transferOut`; a `FileStream` is refused by the checker, S0049, as on the VM); handles (`Channel`, `Mutex`, `Atomic`, `Task`) are shared. A value of any other type (closures as elements, `any`, big ints, a class in a multiple-inheritance family or with a closure field)
makes the strict backend refuse the file, naming the construct (`ymm -t --strict-report`). A vector, a `Path` and other VM objects are captured and sent but not yet accepted as a parameter or a function result by the backend in general (a refusal that has nothing to do with tasks). `TransferError` for a returned `@x` is raised when the task runs.

**How a value crosses (N7, D201).** The sender makes the copy with `ys::xfer` (`include/ylang/strict_rt.hpp`), the VM's `transferOut`: one memo for the whole copy (an object or list reached twice is copied once, cycles stay cycles), a `__copy__`
hook runs *instead of* the field copy (once, in the sender, in the VM's order; its result is taken as it is, a hook that returns nothing falls back to the field copy), `__clone__` never runs, and the hook of the root is skipped when nothing else holds it (a temporary is moved, a variable is held).
Where it happens: the captures of `spawn<<..>>` (a by-value capture of a hooked object first runs the hook at the closure's creation, then the spawner copies), the arguments of `spawn f(..)`, `send` / `try_send` / `Mutex[T](v)` and the value of a `select` send case (copied when that case is chosen), a task's result (copied when the task ends and again by every `join()`), `lock()` / `read()` / `write()` in an expression.
The copy shares nothing with the original: the reference counts of objects and cells are not atomic, and a worker only ever touches a count of a value that it owns, so no new atomics were needed. `@const x` shares nothing either (the VM shares a frozen graph; a copy of a const value cannot be told apart): the graph is walked first and an object with `__destruct__` or `__copy__` raises the VM's `TransferError` text in the spawner.
The captures of a task body are never destroyed by the VM (their `__destruct__` never runs), the copies a native task holds are marked dead the same way (an object of a C++ library is not a copy but shared: the task that holds it last releases it when it ends, before `join` returns); an error that leaves a task goes to its joiner and destroys nothing outside the task; a task's result lives in the task's record and dies with the last handle to it (N10; before, both the VM, by a leak of its record, and the native runtime, by `grave_keep`, kept every result to the end of the program). Its `__destruct__` runs in the task that drops the last handle (a task nobody holds: when it has finished, the handle is a temporary), the same on the VM and natively. A server that starts one task per request runs in constant memory: `tests/concurrency/native/n10_memory.ymm` checks it for joined, dropped and detached tasks, failures, channel hand-offs and `cancel_after`.

Semantics that match the VM (tested by `tests/concurrency/native.sh`, 31 of the 38 programs of `strict_examples/book/ch17`; the other seven are refused at build time, none gives different output):
scope-exit join (the handle's last reference dies: the task is joined, an unjoined failure is raised there), a scope that ends by an error cancels its tasks first, `return` / `break` / `continue` that leave a block with handles cancel them
then join (`ys::tk::ScopeMark`), cancellation is sticky and raises `CancelledError` (not an `Error`), `finally` and `catch CancelledError` bodies and `__destruct__` are shielded for at most `--cleanup-grace` seconds
(`ys::set_shield`: the deadline timer of the task ends the grace time), `DeadlockError` for a quiescent
program (the main task gets the VM's text listing the blocked tasks) and for join and lock cycles, `Channel[T]` timeouts, `TimeoutError`, `ClosedError`, `OverflowError` of `Atomic` add / sub, a task stack of 64 KB (128 KB on macOS arm64, where frames are larger)
(`--task-stack=`, with a guard page for the first 20000 tasks and a stack-address check in every call inside a task, so a runaway recursion is a catchable `RecursionError`).

Differences from the VM, all documented here on purpose:

* Several unjoined failures in one scope raise one `AggregateError` in spawn order, as the VM does (`e.errors` is native since N4). A block that holds task handles is a C++ `try` whose handler (`ScopeMark::unwind`) merges the failures of its tasks into the error that unwinds it: the scope's own error first, then the tasks in spawn order (N7; the VM's `unwoundErrs`). `TaskFailedError` is raised for an error object that holds a closure with an `@` capture in any field, list element or nested object (N7; `ys_xbadw`).
* `current_task()` as a value (a `Task` handle that can be sent through a channel and joined) and `spawn f()` of a function value held in a variable are native (a closure with an `@` capture of a non-handle raises `TransferError` in the spawner).
* `--deterministic=SEED` is deterministic and reproducible (a seeded run queue, a virtual clock for `sleep` and timeouts, a seeded `select`), but it is the native scheduler's interleaving: the same seed does not pick the same
  interleaving as the VM. A program whose output depends on the interleaving of a seed (`lost_update`-style races) must be compared with the VM only for properties, not byte for byte. `ymm -t` bakes one seed into the program
  (`--deterministic=A..B` is a VM feature: run the executable once per seed with `YS_TASK_FLAGS=deterministic=N`). The flags `--task-stack`, `--task-budget`, `--cleanup-grace` are baked in too, and `YS_TASK_FLAGS` overrides them at run time.
* `input()` is not native in strict files at all today, so a task never waits on stdin natively.
* Not native yet (the file is refused, `--strict-report` names it): a closure or a big int as a task value (a `bigint` argument is refused by name: native tasks do not move a VM heap box between workers yet); `Task.fold` over lists of strings, objects, tuples and nested lists, and `Task.each/map` over lists of objects or tuples, run as a plain loop over one transfer copy of the list (not split over workers). Flat int / float / bool lists are split; since 30 Dec 2026 also `Task.each/map` over lists of strings and nested lists of scalars, in a program without `__destruct__` and `__copy__`: every chunk copies its own elements; `__copy__` in a class that inherits or is inherited; a `spawn<<..>>` capture of a collection that holds hooked objects (the by-value binding of the container is not modelled; sending or returning such a collection is native).
* A `select` send case copies its value (and runs the `__copy__` hook) with no channel lock held, as the VM does (N10): the case is picked under the locks, the locks are given back, the copy is made, the locks are taken again and the pick is checked once more (a case that is not ready any more waits again, the copy is kept for it). A hook runs at most once per case and select, only for a chosen case.
* `exit()` and `System.Exit()` keep a program on one worker (`mt-unsafe`) when a task can reach them, a class has a destructor, or a task holds a file or an object of a library; called by the main program only, they end it at once while the workers run (30 Dec 2026). The same holds for C functions (`ffi`): called by the main program only, they do not keep the tasks on one worker. What it needs to stop the other workers cleanly: a global exit request that every worker sees at its next tick / scheduler turn (`tick_slow`, `loop`), a nudge of the idle workers, a rendezvous in which each worker parks and is counted, then the sweep of every registry (not only the dead sets, `sweepable()`), the flush of stdout and `_exit(code)` by the caller; a worker inside a blocking system call (`input`, a bridge call) cannot park, so the rendezvous needs a timeout and a fallback. Not built in N10.
* A function that is both called normally and spawned and that returns `@x` raises `OwnershipError` where the VM raises `TransferError` (only a `spawn<<>>` body that returns `@x` is matched).
* `strict_rt`'s own per-call globals (call depth, stack floor, the try registrations, the scope marks) are saved and restored at every task switch; its `thread_local`s (`__copy__` / dispatch bookkeeping) are not, which matters
  only for a task that blocks inside a copy hook.

* I/O that is not in the list above blocks every task (regular files, writes, `FileStream` reads other than `read_line`).
* Native: several workers exist since the multi-worker runtime (section "Native workers"); preemption by priority inside a running task. Built in 1.4: a parallel `Task.each/map/fold` for lambdas that capture scalars, a `Thread` that is an OS thread of its own (native only).

## Concurrency 1.2 (native 1.1 API, platform backends)

**The 1.1 API in strict native programs** (`ymm -t`, one worker; output is the VM's, tested by `tests/concurrency/native.sh` over `tests/concurrency/native/*.ymm`, same program run by the VM and as a native executable):
* `cancel_after(seconds)` / `cancel_after(None)` / `timed_out()` on `Task[R]` and `Thread[R]`: the deadline is a second timer of the task (`Handle::cancel_after` in `src/task_rt.cpp`), on the virtual clock under `--deterministic`; the task gets `DeadlineError` (a `CancelledError`: `catch Error` does not see it, `ys::Error::is("Error")` knows it); a pending deadline counts as a pending timer for the deadlock check.
* `spawn f(x) at low|normal|high` and `spawn<<..>> at ..`: three run queues (`rq_lo`, `runq` normal, `rq_hi`), taken high first, every 61st decision from the lowest non-empty one; a child starts at its parent's own level. Inheritance through `Mutex`, `RwLock`, `join` (and the chain of waits) is `prio_raise` / `prio_recompute` in `src/strict_task_rt.cpp` (the VM's rules; the level is lowered again when the wait ends or the lock changes hands). A program that never uses `at` keeps the one queue and a flag check (`g_prio_used`).
  Limit: joining a task that has not started yet lifts that task directly and does not lower it again if the join is cancelled before it ends.
* `RwLock[T]` for `T` int, float, bool, str and flat lists of them: `let r = rw.read()` is a `const` reference (`ys::tk::ReadGuard`), `rw.write()` a mutable one (`WriteGuard`), both unlock at the end of the scope; in an expression they give a copy. Writer preference, no upgrade (`DeadlockError` with the VM's texts), deadlock cycles through RwLocks, Mutexes and joins are found by one search over the wait graph (`targets()`), a cancelled waiter leaves the queue and gives back a grant it did not use. `try_read()` / `try_write()` (a `T | None` result) are refused natively.
* `Task.each/map/fold(items, ...)` over a list of int, float or bool, with a result of int, float, bool or a list of those: a plain loop (`ys::tk::task_each/map/fold`); the combine function of `fold` is checked, not called (with several workers they run in chunks since 1.3, see there).
* `Thread.start(f, args)` and `Thread.start<<caps>>: {...}`: a task named `thread N` (same class of handle as a task; one worker, so it is the VM's model). Since 1.4 natively an OS thread (section "Native workers").
* `strict_rt`'s depth counters (`disp_depth`, `nest_depth`) are saved and restored at every task switch (plain loads and stores). The two bookkeeping vectors of copy hooks and `===` (`hk_stack`, `OeqGuard::active`) are not: a task that blocks inside a `__copy__` hook or an equality comparison of objects can still see the other task's entries; an object that crosses a task runs its hook in the sender, so this needs a hook that blocks.

**Backends** (`include/ylang/task_platform.hpp`, `YS_NATIVE_TASKS`): Linux x86-64 (hand-written switch, epoll + timerfd, as before), Linux arm64 (`src/ctx_switch_aarch64.S`: AAPCS64 registers, 176-byte frame), macOS (`<ucontext.h>` switch, `poll(2)` for descriptor waits and timers). `-DYS_CTX_UCONTEXT -DYS_IO_POLL` force the macOS backends on Linux: `tests/native_rt/run.sh portable` runs all runtime tests with them (they pass). Windows (fibers) is written for Concurrency 1.3 but not tested (section "Concurrency 1.3"): without `-DYLANG_WIN_FIBERS=ON`, `ymm -t` refuses concurrency there as before.
Status: arm64 is only assembled (`tests/native_rt/run.sh arm64`, clang cross assemble; no qemu-user or arm64 machine here), macOS is only run through the portable mode on Linux; the arm64 and macOS CI jobs have to confirm them. `swapcontext` saves the signal mask with a system call, so the macOS switch is slower than the assembly ones (measured in `portable` mode on Linux: 250 ns against 20 ns per switch, a channel ping-pong 882 ns against 104 ns).
**TSan:** `tests/native_rt/run.sh tsan` builds the runtime tests with ThreadSanitizer (ucontext switch, so TSan sees the stack switches); clean except for two stress tests it skips (`throughput`, `memory`: 100k tasks). One worker means there is nothing to race yet; the target is there for the multi-worker runtime.

**Not done in 1.2**: Windows fibers, arm64 and macOS CI runs. The multi-worker runtime (`--workers`, thread-safe channels, TSan) is the next section; what is left of it is in `docs/longtail.md`, "Concurrency workers".

## Native workers

Design and measurements: `docs/concurrency-workers.md`. A native program (`ymm -t`, strict, Linux x86-64 / arm64 / macOS backends) runs its tasks on several worker threads.

* **How many.** The number of hardware threads by default. `ymm -t --workers=N prog.ymm` bakes `N` into the program (0 = hardware threads), `YMM_WORKERS=N` or `YS_TASK_FLAGS=workers=N` overrides it when the program runs.
  `--deterministic=SEED` always runs one worker (the seeded run queue, the virtual clock and the seeded `select` are unchanged and reproducible). The VM stays single worker.
* **Pinned tasks.** A task runs on one worker for its whole life: it is placed (round robin over the workers) when it is spawned, and a worker that has nothing to run steals a task that has *not started yet*
  (never the main task). A task that wakes (channel, lock, join, timer, I/O) wakes on its own worker. So everything a task saves at a switch (call depth, stack floor, try registrations, scope marks) is per worker, and ordinary values
  (lists, strings, objects) never need atomic reference counts: they are only touched by one worker at a time, and what crosses is copied or handed over under the scheduler lock. Reference counts of the runtime handles
  (`Channel`, `Mutex`, `RwLock`, `Atomic`, `Task`) are atomic once more than one worker runs, plain increments with one. A `@const` capture of a list is a copy per task natively.
* **Channel tasks spread (30 Dec 2026).** Tasks that loop over a channel never end, so their length says nothing. The runtime measures the running time per received message for each `spawn` in the program
  (`ys::SpawnSite`, the first 64 slices). When a message costs more than a hand-off (50 us, `YS_STEAL_MIN_US`), the tasks of that `spawn` that have not started go to idle workers at once, and later ones are placed on the
  worker with the fewest tasks. Small messages stay on one worker. A task whose body loops over a channel and prints nothing (`Emitter::quietCrew`) starts only when the first task of its `spawn` has had a message, or when
  nothing else can run: started earlier it would only wait, and a started task cannot move.
* **Parallelism.** CPU-bound tasks (a parallel map written as tasks, a worker pool) run in parallel. Since 1.4 a `Channel` has a lock of its own and an uncontended `Mutex` lock is one atomic operation: an operation that neither waits nor wakes takes no scheduler lock, and a hand-off between two tasks
  of one worker takes none either. A program that is bound by channel or mutex traffic (a pipeline of tiny messages, 8 tasks hammering one `Mutex`) gets no speedup from more workers (the work is serial) but is no longer slower than with `YMM_WORKERS=1`; a program that spawns very many tiny tasks
  is no slower on several workers than on one: since 1.4.1 the other workers (and the locks) start only when the tasks that ended outlast a hand-off (about 50 us) and a task has waited 10 ms, so a program of tiny tasks never starts them. Numbers: `docs/concurrency-workers.md`, "Measured in 1.4.1". Tasks that are cheaper than a hand-off are not stolen (`YS_STEAL_MIN_US`, 50 us).
* **What changes against the VM.** The output of tasks that print is in the order the tasks happen to run: `println` from two tasks may interleave per line in any order (a single `println` is one write). Priority levels (`at low|normal|high`) order the *runnable
  tasks of one worker*, inheritance works across workers but the ordering is not global. Which task closes a deadlock cycle (and so gets the `DeadlockError`) depends on the timing. `Thread.start` is an OS thread of its own (see below); under `--deterministic` it is a task. A program that is deterministic in the VM because tasks only switch at waits is only guaranteed to produce the same *lines* in some order; `tests/concurrency/native.sh` checks the exact output with one worker and the sorted lines with several.
* **Programs that stay on one worker.** The emitter marks a program `mt-unsafe` when its generated C++ reaches runtime parts that are not audited for threads: the VM bridge (`ys::V`, dicts, sets, unions, vectors, bytes, FileStream, json), big integers, classes with `__destruct__` or
  reference cycles, `input()`, `exit()`. (A program that calls C, `extern`, is no longer in this list: its tasks share one worker, its `Thread.start` threads are real; see below.) It runs on one worker with the same output (`YS_WORKERS_NOTE=1` prints a note when `--workers` asked for more). The list is one function, `mtUnsafeCode` in `src/transpiler/strict_emit.cpp`.
* **Shared plain values keep a program on one worker (D214).** A number, string, list or object has a plain reference count and no lock: two workers must never touch the same one. What a task gets is a copy, so the
  only ways to share are a global variable, a static field, a cached function and what a function value captured (a handler that a library calls from many tasks). `Emitter::sharedStateOf`
  (`src/transpiler/strict_emit_conc.cpp`) follows the calls from the code that tasks start with. Shareable: `let const` numbers, strings and flat lists of numbers, the same kinds without `const` when nothing
  in the program changes them, and `Atomic`, `Mutex`, `RwLock`, `Channel`, `Task`. Anything else marks the program `mt-unsafe`, and `ymm -t` prints a note that names the reason. Calls are followed by name, so the check can
  be stricter than needed, never looser.
* **Libraries that start tasks.** A program that imports a library which uses `concSpawn` (Http.Server) gets the task runtime even when it has no `spawn` of its own; the first such task starts the other workers.
* **OS threads for `Thread.start` (1.4).** A native `Thread.start(f, args)` / `Thread.start<<caps>>: {...}` runs on an OS thread of its own (not one of the pool's workers): a long C call (`extern`) or an OS-level sleep in it blocks that thread only, and the thread's task sends,
  receives, locks, joins and is cancelled like any task (a wake from another worker reaches it through its own queue). The tasks the thread spawns stay on the thread (they are not stolen), so a thread's FFI handles are used by its own OS thread only. The thread ends with its task and the tasks that task spawned; the program waits for it.
  `--deterministic` and `mt-unsafe` programs keep the task. A program that calls C keeps its *tasks* on one worker (a C library is not known to be thread safe) but its threads are real: that is the program shape the thread is for (a library that must stay on one thread, a blocking call beside the rest).
  The VM keeps `Thread.start` a task. `tests/concurrency/native/thread_os_sync`, `tests/strict/native/thread_os_ffi_overlap`.
* **Tests.** `tests/native_rt/run.sh [plain|portable|tsan|asan]` (runtime and strict task layer on 2 to 4 workers), `tests/native_rt/stress.sh [plain|tsan|asan] ROUNDS` (every strict task program of ch17, `tests/concurrency/native` and the benchmarks, many rounds, 2 to N workers, instrumented runtime),
  `tests/native_rt/bench.sh` (speedups), `tests/concurrency/native.sh` (exact with one worker, same lines with four).

## Concurrency 1.3

### Detached tasks

```
spawn detached<<work("a", 3)>>                 ~ a call: the arguments are copied for the task, like spawn f(x)
spawn detached<<@log>>: { log.send("hi") }      ~ a body with a capture list, like spawn<<caps>>: { }
```
* No handle: the expression is `None` (a strict file types it `None`; `spawn detached<<f()>> at low` is not a form: the level is the parent's). Nothing joins the task and leaving a scope does not wait for it.
* **An error inside a detached task** is printed to stderr (`error in detached task 3: ValueError: boom`, stdout is flushed first) and the program goes on. It is not an `AggregateError` entry anywhere.
* **When main ends**, every detached task still running gets `CancelledError` (sticky, `finally` and `catch CancelledError` run, cleanup grace as for any cancel) and is waited for; then the program ends.
  A detached task is a child of nobody: cancelling the task that started it does not cancel it (only the end of main does). Its own children are joined at its scope exits as usual.
* VM: `__spawn_detached` / `__spawn_block_detached` in `src/conc.cpp` (`TaskRec::detached`). Native (strict files): `ys::tk::spawn_detached` in `include/ylang/strict_task.hpp` (the handle of `ys::spawn` is dropped; the runtime's end-of-program cancel and drain does the rest).
* The name `detached` is only special directly after `spawn` and before `<<`.

### Sockets inside tasks (library hook)

`concWaitFdFor(fd, forWrite, timeoutSeconds, line, col)` and `concCanYield()` (`ylang/conc.hpp`) are the hook for native libraries: inside a task, while another task is alive (VM or native, a socket on Windows, not
`--deterministic`) the call parks the task until the descriptor is ready or the time passes (1 ready, 0 timed out) and the other tasks run; a cancel or a `cancel_after` deadline of the task is
raised from the call (`CancelledError` / `DeadlineError`); outside a task, with no other task and under `--deterministic` it returns -1 ("not handled": the library waits by itself, as before).
The `Socket` library (repository `y-lib-httplib`, `docs/socket.json`) uses it for every waiting call (`accept`, `connect`, `recv`, `read`, `read_line`, `send`, `write`, `wait_readable`, `select`, the TLS
handshake); `Socket.resolve` and every other lookup run `getaddrinfo` on a helper thread while the task waits on a pipe (on Windows a pair of loopback sockets). On Windows the descriptor must be a socket, and `WSAPoll` reports a refused connection only from Windows 10 2004. Native builds (`ymm -t`) call libraries through the VM bridge; since 1.5 the hook works for a native task too (see "Concurrency 1.5").
`SocketError` (E-code -3300500, a subclass of `IOError`, `ymm explain SocketError`) carries the system's errno in `e.code`.

### Other changes

* `ymm -t` of a file that is not `#mode=strict` and uses tasks is refused as before, and the message now names the line of the first construct that blocks and suggests `ymm strictify <file>`.
* `--workers N` (also `--workers=N`) is accepted by the VM: it runs tasks on one worker and prints one line to stderr saying so when N is not 1; native builds use N.
* A failed task joined by several tasks at the same moment (several native workers): each joiner now gets its own copy of the error payload made under the scheduler lock (`ys::clone_error`); before, two threads copied one non-atomic count.
  An error that carries a user class object is still shared (rare).

* **Native worker placement (1.3).** A spawned child now starts on its parent's worker and stays there unless an idle worker takes it: a task that has waited unstarted for 10 ms (`YS_STEAL_US`) is stolen, and the worker that spawned a batch
  does not start the batch itself while it has a started task to run (for up to 2 s, `YS_LOCAL_US`; it was 200 ms until Fixes 15, which pinned the tail of a batch of long CPU-bound tasks to the first worker). A batch of tiny tasks, a `spawn` + `join`, a channel pipeline and a hot `Mutex` therefore stay on one worker (no hand-offs, no cache traffic);
  a batch of CPU-bound tasks spreads over the idle workers once it is old enough. Measured numbers: `docs/concurrency-workers.md`, section 11. A fresh task that waits behind a CPU-bound started task on a busy worker can wait up to 2 s to start.
* **Parallel `Task.each/map/fold` (native).** With several workers the list is cut into one chunk per worker; each chunk is a task the caller joins before it returns. Only when every function given is a lambda with an empty capture list
  (`<<>>`; the emitter marks it `pure`) or a trivially copyable closure: any other function keeps the plain loop. `fold` calls its combine function (associative, `init` its identity, as always documented). The first failing chunk in order
  raises; the others are cancelled and awaited. Elements are flat (int, float, bool) and read only, so nothing is copied. The VM keeps the plain loop.
* **Checker warning W0049 `copied-task-items`.** In a strict file `Task.each/map/fold(items, ...)` where `items` is a list, set or dict whose elements are not plain numbers, strings or booleans and the argument is not a `let const` variable
  (or an `@const` reference) is deep-copied for the tasks: the checker says so (a warning, never an error; `ymm explain W0049`). It comes from the typed pass through `StrictOptions::warnings`, so it is shown by `ymm file.ymm` and not by the linter-only commands.
* **Windows native tasks (fibers) are written, not tested.** `src/task_rt.cpp` has a `YS_CTX_FIBER` backend (`include/ylang/task_platform.hpp`): Win32 fibers (`CreateFiberEx` per task with a reserve of the task stack plus the unwinder's headroom, `SwitchToFiber`;
  each worker converts its thread with `ConvertThreadToFiber`), `WSAPoll` for descriptor waits and timers (a socket pair on the loopback is the nudge of a sleeping worker), a vectored exception handler for `EXCEPTION_STACK_OVERFLOW` (the same
  `RecursionError` text and exit status 1), `SetThreadStackGuarantee`. It is compiled in only with `cmake -DYLANG_WIN_FIBERS=ON` (MinGW g++; the define reaches ymm and the programs it builds); without it `ymm -t` still refuses concurrency on Windows
  as VM-only. The job `.github/workflows/windows-tasks.yml` builds it and runs `tests/native_rt/run.sh plain`, the stack guard check, a native program with spawn / Channel and `tests/concurrency/native.sh`. That job is
  the only place where this backend runs: it is developed on Linux. Known limits: `wait_fd` takes sockets only (WSAPoll), the guard test of `run.sh` and the `throughput` / `memory` stress tests do not run there, MSVC is not supported (the backend needs `cxxabi.h` and GNU `thread_local`), no `--workers` change to the main thread's 1 GB stack (the root fiber reserves it).
* **Fixed (found by the sanitizer runs of this session).** Several tasks joining one task at once: every joiner re-recorded the outcome (a data race with the reader of `err`, TSan), and a joiner's `wait_on` pointer could outlive the joined task's `Info` (a use after free in the deadlock search, ASan). `tests/native_rt/run.sh tsan` and `asan` failed on `strict error_shared` before; they pass.

### What 1.3 did not do (see `docs/longtail.md`, "Concurrency 1.3")

* **The VM stays on one worker**, `--workers N` is accepted and ignored (owner ruling: the default stays one worker at today's speed). Not started: the atomic reference counts behind the flag (a second thread turns every `std::shared_ptr` count atomic, 15 to 42 % on object code), and the open rows of "Read paths and hidden mutation" (function memo caches, `OverloadObject::signatureCache`, `Chunk` inline caches and quickening, `DictObject::refreshModule`, the collector's lists, `InstanceObject::fields`), the interpreter's global state (one `Interpreter`, the module loader, the C stack depth counters, `concSchedulerState`) and the VM stack per worker. It is a design task of its own; nothing in this session tried to land a subset, because a subset that runs two VM threads is not safe without all of it.
* Worker performance, what is still above 1 worker: `pipeline` 0.90x and `spawn_only` 0.91x (every channel / spawn operation still takes the one scheduler lock when several workers run; an uncontended lock costs about 40 ns per operation), `mutex_contention` 0.5x. Per-object locks and a same-worker channel fast path were not built: they need a scheme that is safe against a wake from another worker (`block_on` drops the global lock at the switch) and the measurement shows the lock is not what the placement change left behind. FFI handle pinning stays trivially true.

## Concurrency 1.5

### File I/O parks the task (VM and native)

`FileStream` operations on a regular file (`read`, `read_lines`, `read_line` when the line is not buffered, `read_bytes`, `read_raw`, `write` of 16 KiB or more or with `replace`, `write_bytes` of 16 KiB or more, `truncate`, `clear`, `close` of a file that was open for writing, `for line in f`), `FileStream` `copy_to`, `Os.Copy` and `Hash.sha256_file` / `md5_file`
run on one of up to four helper threads while the calling task is parked; the other tasks keep running (a task that writes 100 MB does not stop a ticking task). The helper touches only the stream and plain buffers, never a y-- value. Short operations (a small write into the stream buffer, `flush`, a line already buffered) run in the task as before: the helper costs about 20 microseconds. On Linux a read of up to 1 MiB whose data lie in the page cache runs in the task too: it does not wait for the disk (asked with `preadv2` and `RWF_NOWAIT`).
* Outside a task, with no other task alive, under `--deterministic` and on Windows the operation just runs (blocking, as before). Order, results and errors are the same: an exception of the operation is rethrown in the task.
* One operation at a time per stream: a second task that uses the same handle waits (polling every millisecond) until the first is done; two handles of one file are independent (like two threads).
* A cancel or a deadline that arrives while the operation runs is raised when the operation has ended (the helper holds the task's buffers).
* **`Direction.APPEND` handles are opened with `O_APPEND`** now (`std::ios::app`): two handles that append to one file from two tasks never overwrite each other (before, a seek to the end followed by the write was not atomic, which cannot show while one thread does everything).
* Native programs: the same code (a native program calls `FileStream` through the VM bridge). The hook that makes it work is below.

### Library calls park a native task

`concCanYield()`, `concWaitFd()` and `concWaitFdFor()` (`ylang/conc.hpp`) also work when the caller is a native task: `src/strict_task_rt.cpp` registers `g_concNative` (`ylang/conc_hook.hpp`) and the wait is `ys::wait_fd_for` (epoll, `poll` on macOS) with the task parked; the timeout is a timer entry of the same task. `Socket` calls (`accept`, `connect`, `read`, `read_line`, `write`, `wait_readable`, ...) therefore park a native task exactly as they park a VM task, and the file layer above works in native programs.
Test: `tests/concurrency/socket_native.sh` (an echo server task, four client tasks and a ticker; builds the Socket library against this tree). **Still one worker** for such a program: the bridge (`ys::V`, `call_func`, `call_mod`, the VM's interpreter and its caches) is not safe for two workers, and the emitter marks every program that uses it `mt-unsafe` (`docs/concurrency-workers.md` section 16 says what lifting that needs).
A library object cannot be held by a native task (a task holds int, float, bool, str and lists of them): each task opens its own socket, and a library property (`addr.port`) is not native yet (use a method that returns text).

### `extern` inside a function, natively
A native program may declare `extern` blocks inside functions. The block binds when it runs; a function declared by it may be passed as a value (a lambda or a `function[...]` variable). `ThreadAffinityError` is raised natively with the VM's message (`tests/ffi/strict_thread_affinity`). See `docs/ffi.md`.

### Tasks of a `Thread.start` thread can be stolen
The tasks a `Thread.start` OS thread spawns (and `Task.each/map/fold` inside it) are no longer pinned to the thread: pool workers steal them like any other task (24 CPU-bound children of one thread: 2.5x on 12 workers, before 1.0x). A program that calls C (`extern`) keeps them on the thread (its handles are pinned there and its pool is one worker anyway).

