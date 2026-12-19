# Ymm Concurrency: Research Findings and Proposed Architecture

**Date:** 2026-12-15\
**Status:** Design proposal; not an implementation specification\
**Project:** Ymm / y-- (`.ymm`)\
**See also:** `docs/concurrency-design.md` (the semantic design with owner answers) and `docs/concurrency-proposal.md` (2026-12-19: model survey, recommended first version, phases, owner questions)

## Executive summary

Ymm should provide three related but distinct concurrency models:

1.  **Native threads** for dedicated workers, blocking operations, and
    explicit OS-thread control.
2.  **Lightweight tasks** scheduled over a bounded worker pool for
    general concurrent work.
3.  **Stackless asynchronous tasks** (`async` / `await`) for operations
    that can suspend while waiting for I/O, timers, or other events.

The language should make the common path simple while retaining explicit
control. The proposed small keyword set is:

-   `spawn`: schedule concurrent work.
-   `async`: declare an asynchronous function.
-   `await`: suspend the current async task until an operation
    completes.
-   `yield`: cooperatively yield execution.

Thread handles, task groups, mutexes, channels, atomics, and thread
pools should be library types rather than reserved keywords.

The most important design requirement is not merely fast scheduling. It
is safe ownership and access to values across execution contexts. ARC
alone does not make mutable objects thread-safe.

## 1. What existing systems teach us

### C / POSIX pthreads

-   Pthreads provide a thin abstraction over native OS threads.
-   Mutexes, condition variables, read/write locks, barriers, and thread
    lifecycle operations are explicit.
-   This model is useful for low-level control and has relatively little
    runtime machinery.
-   Creating a large number of OS threads is not an appropriate
    substitute for lightweight tasks.
-   The programmer must reason about shared mutable state, lock
    ordering, lifetimes, cancellation, and error paths.

**Lesson for Ymm:** keep a thin native-thread layer available, but do
not make it the default abstraction for every concurrent operation.

### C++

-   `std::thread` represents a native thread.
-   `std::jthread` adds RAII-oriented joining and cooperative stop-token
    support.
-   `std::mutex`, `std::shared_mutex`, `std::condition_variable`, and
    `std::atomic` provide useful primitives.
-   Standard C++ threads do not themselves provide a general lightweight
    task scheduler.
-   RAII is a valuable model for ensuring locks and thread resources are
    released on all control-flow paths.

**Lesson for Ymm:** use RAII internally and expose scoped locking APIs.
Do not confuse native threads with scheduled tasks.

### Rust

-   `std::thread` provides native threads.
-   Ownership and borrowing rules prevent many lifetime and aliasing
    errors.
-   `Send` describes values that can be transferred across thread
    boundaries; `Sync` describes types that can be shared through
    references across threads.
-   `Future` represents an operation that may be pending; an executor
    polls futures and schedules them as they become ready.
-   Tokio provides a runtime with task scheduling, I/O integration,
    timers, synchronization, and channels.
-   Async tasks are not equivalent to OS threads. They are cooperatively
    scheduled and should not perform long blocking work on an executor
    worker.

**Lesson for Ymm:** borrow the separation between futures and executors,
and the `Send` / `Sync` capability model. Do not claim Rust-level static
safety unless the compiler actually enforces the necessary ownership and
aliasing rules.

### Go

-   Goroutines are lightweight logical execution units, not
    one-OS-thread-per-goroutine.
-   The Go runtime multiplexes goroutines over OS threads using its
    scheduler.
-   Channels make message passing a first-class concurrency pattern.
-   Mutexes, wait groups, atomics, and context-based cancellation
    complement channels.
-   The runtime handles stacks and scheduling, but Go's type system does
    not generally prevent all data races; race detection remains useful.

**Lesson for Ymm:** make task creation simple, separate logical tasks
from OS workers, and provide channels as a first-class library
abstraction.

## 2. Proposed Ymm execution model

Ymm should have three layers sharing a common runtime and
value/ownership model.

### A. Native thread layer

Use `std::jthread` or a platform abstraction internally. Expose a Ymm
`ThreadHandle` with:

-   start/create;
-   join;
-   cooperative cancellation request;
-   completion status;
-   result retrieval;
-   exception/error propagation.

Do not silently detach a thread when its handle is destroyed. Define a
safe lifecycle. Reject self-join and define repeated-join behavior.
Cancellation must be cooperative; do not promise safe forced
termination.

### B. Lightweight task scheduler

Use a bounded number of worker threads, normally based on available CPU
parallelism, with configurable limits. Tasks should be independent
execution contexts scheduled over those workers.

Potential scheduler components:

-   global runnable queue;
-   per-worker local queues;
-   work stealing;
-   wakeup/injection queue for external events;
-   task state machine;
-   cancellation state;
-   completion/result state;
-   task-group accounting.

A task must never execute concurrently on two workers. Scheduler state
transitions must enforce this invariant.

Use a separate bounded blocking pool for operations that may block an OS
thread. Blocking work must not starve the async/task scheduler.

### C. Stackless async runtime

Represent async functions as compiler-generated state machines or
futures. At each `await` suspension point, preserve the instruction
position and all locals that remain live after suspension.

A future should have a poll-like contract:

-   `Ready(value)`: completed;
-   `Pending`: not ready; arrange for the task to be woken when progress
    is possible.

The executor schedules a task when it becomes runnable. An async
function call should create/return a future; it should not implicitly
create an OS thread. `spawn` should schedule a task independently.
`await` should suspend the current async task rather than block its
worker.

For the bytecode VM, preserve the VM frame, instruction pointer, and
live locals in a task execution context. Avoid building a second
interpreter solely for async.

For the C++ transpiler, lower to generated state machines or C++
coroutine machinery. Generated state machines may provide more control
over allocation and runtime behavior, but should be benchmarked against
compiler-supported coroutines.

## 3. Proposed syntax and API

### Minimal language keywords

  Keyword   Meaning
  --------- ----------------------------------------
  `spawn`   Schedule concurrent work
  `async`   Declare an asynchronous function
  `await`   Suspend until an async result is ready
  `yield`   Cooperatively yield execution

Keep `Thread`, `Task`, `TaskGroup`, `Mutex<T>`, `RwLock<T>`,
`Atomic<T>`, `Channel<T>`, `ThreadPool`, and `CancellationToken` in the
standard library.

### Tasks

Illustrative syntax:

``` javascript
func calculate(x) {
    return x * x
}

func main() {
    let task = spawn calculate(10)
    let result = task.join()
    print(result)
}
```

The default `spawn` should create a lightweight scheduled task, not
necessarily a new OS thread.

For explicit native-thread creation:

``` javascript
let worker = Thread.start(calculate, 10)
let result = worker.join()
```

Provide `join_all()` and `join_any()` helpers.

### Async

Illustrative syntax:

``` javascript
async func download(url) {
    let response = await Http.Get(url)
    return response
}

async func main() {
    let a = download(url1)
    let b = download(url2)
    let c = download(url3)

    let results = await join_all([a, b, c])
    print(results)
}
```

Semantics to define precisely:

-   Calling an async function constructs a future.
-   Awaiting a future polls/drives it through the executor and suspends
    the current task if pending.
-   Spawning a future schedules it independently.
-   Blocking calls must not run unbounded on async workers.
-   Define whether `await` is legal only inside async functions.
-   Define exception propagation, cancellation, and dropped-future
    behavior.

### Structured concurrency

Provide `TaskGroup` so child tasks have a bounded lexical lifetime:

``` javascript
func main() {
    let group = TaskGroup()

    group.spawn(work1)
    group.spawn(work2)
    group.spawn(work3)

    let results = group.join_all()
    print(results)
}
```

When the group exits, all children must be completed or
cancellation-requested and joined before the group is destroyed. Specify
how exceptions are aggregated and how cancellation propagates. Detached
tasks should be an explicit advanced operation, not the default.

## 4. Synchronization and safety

### Fundamental rule

A mutable object must not be accessed concurrently by multiple execution
contexts unless the compiler/runtime can establish exclusive ownership
or synchronized access.

ARC protects reference-count bookkeeping and object lifetime only to the
extent guaranteed by the implementation. It does not make the object
being referenced safe for concurrent mutation.

### Value categories

1.  **Immutable values:** may be shared concurrently.
2.  **Owned mutable values:** may be transferred to one task, after
    which the sender cannot use the transferred mutable access.
3.  **Shared mutable values:** require synchronization such as a mutex,
    read/write lock, or atomic operations.

### Send / Sync-style capabilities

Introduce compiler-recognized capabilities:

-   `Send`: a value may be transferred to another execution context.
-   `Sync`: a value may be safely accessed concurrently through shared
    references.

Do not initially allow arbitrary user-defined declarations to assert
these capabilities without verification.

Indicative rules:

  Type               Send                        Sync
  ------------------ --------------------------- ----------------
  Integer            Yes                         Yes
  Immutable string   Yes                         Yes
  Mutable list       Yes by exclusive transfer   No
  `Mutex<T>`         If `T` is Send              If `T` is Send
  Atomic integer     Yes                         Yes

The actual rules must account for nested values, references, closures,
class fields, and object graphs.

### Mutex API

Prefer scoped locking:

``` javascript
let counter = Mutex(0)

func increment() {
    counter.with_lock(value => {
        value += 1
    })
}
```

`with_lock` must acquire the lock, expose exclusive access to the
protected value, and release the lock on normal return, exception, or
other supported control-flow exit.

An explicit guard API may be available for advanced use, but scoped
locking should be the default. Define reentrancy behavior, poisoning
policy (if any), fairness guarantees, and deadlock diagnostics.

### Read/write lock

``` javascript
let database = RwLock(data)

database.read(value => {
    print(value)
})

database.write(value => {
    value.update()
})
```

Multiple readers may coexist; writers require exclusive access. Specify
writer fairness/starvation behavior.

### Atomics

Provide load, store, exchange, compare-and-swap, fetch-add, and
fetch-sub. Default to sequential consistency. Expose weaker memory
orderings only for advanced use, with documented semantics.

### Dynamic versus strict mode

The dynamic type system cannot provide Rust-level compile-time
guarantees unless it adopts additional static restrictions. Runtime
checks can enforce ownership and synchronized access, but must cover
every relevant shared mutation and reference access.

Recommended policy:

-   Strict mode: compile-time ownership/capability checks.
-   Dynamic mode: runtime enforcement for shared mutable state and
    ownership transfer.
-   Native FFI: explicit unsafe boundary with documented obligations.
-   Never silently weaken a safety guarantee.

Do not make every list/dictionary/class internally mutex-protected by
default. That adds overhead and hides synchronization. Prefer ownership
transfer and explicit synchronized sharing.

## 5. Channels and message passing

Channels should be standard-library primitives, not keywords.

Illustrative API:

``` javascript
let channel = Channel(64)

let producer = spawn {
    for i in 0...100 {
        channel.send(i)
    }
    channel.close()
}

let consumer = spawn {
    for value in channel {
        print(value)
    }
}

producer.join()
consumer.join()
```

Provide bounded channels with backpressure and optionally unbounded
channels with explicit memory-growth implications. Define
sender/receiver ownership, close semantics, send-after-close behavior,
receiver termination, and multi-producer/multi-consumer behavior.

Async channel operations must suspend tasks rather than block executor
workers:

``` javascript
let value = await channel.receive()
await channel.send(value)
```

## 6. VM and transpiler integration

### Bytecode VM

A task execution context may contain:

-   task ID and state;
-   current VM frame;
-   instruction pointer;
-   live locals/temporaries;
-   result and exception;
-   cancellation state;
-   wait/wakeup registration.

The scheduler dispatches a task until it completes, yields, awaits, is
cancelled, or reaches a defined scheduling boundary.

Audit all VM global state, module state, allocators, garbage/lifetime
mechanisms, caches, and native bindings for thread safety. Ensure one
task's VM frame is not simultaneously used by multiple workers.

### ARC and containers

If VM values use `std::shared_ptr`, reference-count control-block safety
must not be confused with pointee safety. Audit custom value types and
containers. Decide which are immutable/shareable, transferable by
exclusive ownership, or protected by synchronization.

### C++ transpiler

Lower Ymm operations to native primitives:

  Ymm concept       Candidate C++ implementation
  ----------------- ------------------------------------------
  Native thread     `std::jthread`
  Mutex             `std::mutex` plus protected storage
  Read/write lock   `std::shared_mutex`
  Atomic            `std::atomic<T>`
  Channel           synchronized queue and wakeup mechanism
  Async             generated state machine or C++ coroutine
  Spawn             shared task scheduler

Perform Ymm ownership and safety analysis before C++ code generation.
The C++ compiler should not be expected to infer all Ymm-level ownership
guarantees.

VM and transpiled code should have equivalent observable semantics for
results, errors, cancellation, and synchronization.

## 7. Performance and allocation strategy

Potential optimizations to investigate, not assume:

-   bounded worker count;
-   per-worker runnable queues and work stealing;
-   compact task state;
-   task-state reuse/pooling;
-   per-worker allocation arenas;
-   low-contention wakeup paths;
-   avoiding global scheduler locks;
-   batched queue operations;
-   separate blocking pool;
-   efficient timer wheel or timer queue;
-   deferred reclamation for task frames.

Stable task-frame addresses may be useful for VM references, but
worker-local allocation creates a migration problem. Investigate
transferable allocations, reference-counted allocation regions, or
deferred reclamation before tying task memory to a worker.

Do not optimize based on intuition alone. Measure allocations, cache
behavior, context switches, queue contention, and memory footprint.

## 8. Implementation roadmap

### Stage 1: Native threading

Implement native thread handles, joining, cooperative cancellation,
result/error propagation, mutexes, read/write locks, and atomics.

Acceptance test: create 100 native workers, perform synchronized
increments, join all workers, and verify the exact result. Test
exception paths and destruction behavior.

### Stage 2: Lightweight scheduler

Implement bounded worker pool, task states, work stealing, task handles,
task groups, and cancellation.

Acceptance test: schedule 100,000 tiny tasks without creating 100,000 OS
threads. Verify no task executes concurrently on two workers and all
results are accounted for.

### Stage 3: Async compiler/runtime

Implement async declarations, await suspension points, generated
future/state-machine representation, wakeup registration, async
channels, and timers.

Acceptance test: suspend/resume 100,000 tasks waiting on asynchronous
events. Measure peak memory, task overhead, and worker utilization.

### Stage 4: Safety

Implement Send/Sync-style capabilities, ownership transfer, immutable
sharing, mutex-protected mutable values, strict-mode diagnostics, and
dynamic-mode runtime checks.

Acceptance test: reject deliberately unsafe shared mutation in strict
mode; verify dynamic-mode checks cover every relevant mutation path.

### Stage 5: Native transpilation

Lower concurrency primitives, preserve ownership checks, generate async
state machines, and match VM semantics.

Acceptance test: run the same workloads through VM and transpiled
backends; compare results, exceptions, cancellation, and race-safety
behavior.

## 9. Benchmark plan

Compare against C++ `std::thread`, a representative C++ thread pool, Go
goroutines, and Rust Tokio. Use release builds, equivalent workloads,
multiple runs, and report hardware/compiler/runtime versions.

  Benchmark                     Primary measurement
  ----------------------------- ---------------------------------------------
  1 million tiny tasks          Scheduling throughput and per-task overhead
  100,000 waiting tasks         Memory footprint
  1 million mutex increments    Lock throughput and contention
  1 million atomic increments   Atomic throughput
  Producer/consumer             Channel throughput and latency
  CPU-bound parallel workload   Scaling across cores
  I/O-bound workload            Async throughput and latency
  Cancel 100,000 tasks          Cancellation latency and cleanup
  Deep task nesting             Frame/state memory and overhead

Also record:

-   peak RSS;
-   allocation count and bytes;
-   OS thread count;
-   context switches;
-   CPU utilization;
-   p50/p95/p99 latency;
-   throughput;
-   scaling as worker count changes.

Avoid publishing a single headline speed number. Distinguish task
creation cost, scheduling cost, synchronization cost, and end-to-end
workload performance.

## 10. Key open questions

These need explicit design decisions before implementation:

1.  Does `spawn` accept a function call, a block, or both?
2.  Does `spawn` always schedule on the global executor, or can it
    target a pool?
3.  What is the exact behavior of `join()` inside async code? Is there a
    separate `await task`?
4.  Are task handles affine/consumable, or can multiple owners await the
    same result?
5.  What happens when the last reference to a task handle disappears?
6.  How are exceptions propagated through `join_all()` and task groups?
7.  What is the cancellation contract for a task blocked in native code?
8.  Are mutexes fair, unfair, or implementation-defined?
9.  Is mutex poisoning supported?
10. How does dynamic mode detect aliases that escape through containers,
    closures, globals, and FFI?
11. How are closures and captured references transferred to tasks?
12. Can async tasks migrate between workers, and what state is
    worker-affine?
13. How are timers and OS I/O integrated across Linux, Windows, and
    macOS?
14. What is the minimum supported platform/runtime abstraction?
15. How are shutdown and process exit handled when tasks remain active?

## Final recommendation

Build the ownership/safety model alongside the scheduler, not after it.
Start with native threads and scoped synchronization, then add
lightweight tasks, then async state machines. Keep the language surface
small and put most functionality in the standard library.

The target is not to clone Go, Rust, or C++. It is to combine Go-like
task ergonomics, Rust-inspired ownership guarantees, thin native-thread
access, and an async runtime that fits Ymm's bytecode VM and native
transpiler.

This document is a research-informed proposal, not proof that any
particular implementation will outperform Go, Tokio, or C++. All
performance claims must be established by reproducible benchmarks.
