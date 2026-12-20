// Task context switch for the native task runtime (include/ylang/task_rt.hpp).
// Derived from proto/taskswitch/switch_x86_64.S (measured 8 ns per switch).
// System V: callee-saved are rbx rbp r12-r15, plus MXCSR and the x87 control word.
// void ys_ctx_switch(void** save_sp /*rdi*/, void* new_sp /*rsi*/)
#if defined(__x86_64__) && defined(__linux__)
    .text
    .globl ys_ctx_switch
    .type ys_ctx_switch,@function
ys_ctx_switch:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq  $8, %rsp
    stmxcsr (%rsp)
    fnstcw  4(%rsp)
    movq  %rsp, (%rdi)
    movq  %rsi, %rsp
    ldmxcsr (%rsp)
    fldcw   4(%rsp)
    addq  $8, %rsp
    popq  %r15
    popq  %r14
    popq  %r13
    popq  %r12
    popq  %rbx
    popq  %rbp
    ret
    .size ys_ctx_switch,.-ys_ctx_switch

// First "return" of a new task lands here: r12 = function, r13 = argument.
    .globl ys_ctx_entry
    .type ys_ctx_entry,@function
ys_ctx_entry:
    movq %r13, %rdi
    callq *%r12
    ud2
    .size ys_ctx_entry,.-ys_ctx_entry
    .section .note.GNU-stack,"",@progbits
#endif
