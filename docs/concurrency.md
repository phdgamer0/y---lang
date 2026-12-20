# Concurrency (VM): what works now

Status 2026-12-20, phase 3 (typing, I/O, errors, bytecode) on top of phase 2 of `docs/concurrency-proposal.md`. Tasks run in the VM on ONE worker thread; a task is a coroutine with its
own call stack and its own value stack. There is no second OS thread in the VM (a thread, even an idle one, would make every `shared_ptr`
count atomic: +15-42% on object-heavy programs). Native builds (`ymm -t`) refuse programs that use any of this (see "Not yet").
The 40 programs in `tests/concurrency/` (35 spec programs, `state_guards`, 4 more for the runtime) all pass.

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
New errors: `TransferError`, `ClosedError`, `DeadlockError`, `TaskFailedError` (the task's error could not cross), `AggregateError`, `CancelledError`
(`ymm explain NAME`). Deadlock: a join or lock cycle is raised in the task that would close it; if every task is blocked and no timer is pending,
`DeadlockError` is raised in the main task listing every blocked task. A pending `sleep` is never a deadlock.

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

* Native builds: `ymm -t` refuses `spawn`, `select`, `Channel[...]`, `Mutex[...]`, `Atomic[...]` with the reason "concurrency is VM-only for now".
* I/O that is not in the list above blocks every task (regular files, writes, `FileStream` reads other than `read_line`).
* Windows uses fibers and is not tested; macOS uses ucontext (not tested).
* More than one worker (1.1), `Task.each/map/fold`, priorities, `RwLock`, `Thread.start`, `cancel_after`, detached tasks.
