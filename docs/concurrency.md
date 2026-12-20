# Concurrency (VM): what works now

Status 2026-12-20, phase 3 (typing, I/O, errors, bytecode) on top of phase 2 of `docs/concurrency-proposal.md`, plus the 1.1 API features (`RwLock`, `cancel_after`, priorities, `Task.each/map/fold`, `Thread.start`; section "Concurrency 1.1 API" below) at one worker. Tasks run in the VM on ONE worker thread; a task is a coroutine with its
own call stack and its own value stack. There is no second OS thread in the VM (a thread, even an idle one, would make every `shared_ptr`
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
* Capture rules: `x` / `$x` the task gets its own deep copy (`__copy__` runs once, in the parent; a value nothing else holds is moved);
  `@const x` shares a `let const` value (hook-free graphs only); `@x` only for `Channel`, `Mutex`, `Atomic`, `Task`; any other `@x` is
  `TransferError`. A task cannot return a reference, a FileStream cannot cross (open the file in the task), a closure with an `@` capture
  cannot cross (a named function and a by-value closure can). The same rules apply to arguments of `spawn f(x)`, to `Channel.send`, to results.
* `Task`: `join()`, `done()`, `cancel()`, `cancelled()`, fields `id`, `name` (`task 1`, ...); `current_task()` returns a non-owning handle.
  `join()` of a cancelled task returns `None` (it raises `CancelledError` only in a joiner that is itself cancelled); `join()` twice returns a
  copy of the result again.
* A task has a 64 KB value stack (`--task-stack=BYTES`): runaway recursion inside a task is `RecursionError` and the program goes on.
  Each task also has a 1 MB C stack (virtual memory, committed on use); natives that call back into the VM may nest 24 deep inside a task.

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

`sleep(seconds)`, `yield()`. `t.cancel()` cancels the task and the tasks it started: the task gets `CancelledError` at its next wait or loop
turn, again at every later wait (sticky). `CancelledError` is not an `Error`: `catch Error` does not see it; `finally` and `catch CancelledError`
do. While a `finally` or a `catch CancelledError` body runs, waits are not cancelled (cleanup may block), at most 5 s (`--cleanup-grace=S`).
New errors: `TransferError`, `ClosedError`, `DeadlockError`, `TaskFailedError` (the task's error could not cross), `AggregateError`, `CancelledError`, `DeadlineError`
(`ymm explain NAME`). Deadlock: a join or lock cycle is raised in the task that would close it; if every task is blocked and no timer is pending,
`DeadlockError` is raised in the main task listing every blocked task. A pending `sleep` is never a deadlock.

## Concurrency 1.1 API (one worker)

These features are the API of concurrency 1.1 (`docs/concurrency-1.1-design.md`, section 4), built and tested at one worker: semantics and ordering are the final
ones, there is still no second OS thread in the VM (owner decision 2026-12-20: the VM stays single worker). Native builds refuse all of them ("VM-only for now").

```
let rw = RwLock[dict[str, int]]({})
let r = rw.read()            ~ a read guard: a const view, many readers at once, unlocks at scope end
let w = rw.write()           ~ the write guard: one writer, nobody else; w["k"] = 1
rw.try_read()   rw.try_write()           ~ the guard, or None when the lock is not free
```
* Writer preference: a reader that arrives while a writer waits queues behind it, even if other readers hold the lock; locks are handed to the waiters in order
  (a run of readers at the front enters together). No upgrade or downgrade: `write()` while the task holds a `read()` guard is `DeadlockError` ("use write() from the
  start"), `read()` while it holds the write guard too. A deadlock cycle through RwLocks and Mutexes and joins is found like before (the reader set is searched).
  A read guard is `@const`: a write through it is `ConstError` (and the strict S-code `read-guard-write`, S0051). `@rw` is the capture, as for `Mutex`.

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
  (a sync object or `@const` of a frozen value is fine). A failing element stops the loop and its error is raised. `map` and `fold` results are transferred like a task result. `fold`: the combine function must be associative with `init`
  its identity (that is what splitting over workers needs); with one worker it is checked but not called.

```
let t = Thread.start(worker_main, config)      ~ a function call: the arguments are transferred like spawn's
let t2 = Thread.start<<@const table, jobs>>: { ... }
println(t.join())
```
* In the VM `Thread.start` is a task on the one worker with the class `Thread` (`t.name` is `thread N`): same API as `Task` (`join done cancel cancelled cancel_after timed_out`), same transfer rules, joined at scope exit.
  It exists so programs written for it today keep working when threads become real. FFI affinity (a library handle opened in a `Thread.start` thread is pinned to it, `ThreadAffinityError`) is not here:
  there are no FFI handles in the VM yet (hook: `spawnImpl` in `src/conc.cpp`).

Strict files: `RwLock[T]` (`read()`, `write()` give `T`; `try_read()`, `try_write()` give `T | None`), `Thread[R]`, `t.cancel_after(num | None)`, `t.timed_out()`, `spawn f(x) at high`,
`Task.map` gives `list[R]`, `Task.fold` gives its accumulator type, `Thread.start(f, x)` gives `Thread[R]`; a write through a read guard is S0051 `read-guard-write`.
Lambdas given to `Task.each/map/fold` go through the same capture checks as `spawn<<>>` (S0048). Not done in the checker: the "items is deeply copied" note.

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

Strict backstop: a write through a read guard (assignment, a changing method, `r[i] = v`) is `read-guard-write` (S0051). Calling a cached function from a reader is not refused (the open row above).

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
worker polls its descriptors with the next timer as the timeout). Regular files stay blocking reads (they do not wait for a peer). Not covered: other `FileStream` reads
on pipes, writes that block on a full pipe, sockets (there is no Socket module yet), Windows (the call blocks, as before), `--deterministic` (the call blocks: the virtual clock
cannot wait for an outside event). The same functions are the hook for libraries: `concWaitFd(fd, forWrite, line, col)` in `ylang/conc.hpp`.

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

* Native builds: `ymm -t` refuses `spawn`, `select`, `Channel[...]`, `Mutex[...]`, `RwLock[...]`, `Atomic[...]`, `Task.each/map/fold` and `Thread.start` with the reason "concurrency is VM-only for now".
* I/O that is not in the list above blocks every task (regular files, writes, `FileStream` reads other than `read_line`).
* Windows uses fibers and is not tested; macOS uses ucontext (not tested).
* More than one worker (1.1: native only; the VM stays single worker), detached tasks. A real parallel `Task.each/map/fold`, preemption by priority inside a running task, a `Thread` that is an OS thread.
