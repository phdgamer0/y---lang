// Task context switch for the native task runtime on Linux arm64 (include/ylang/task_rt.hpp). AAPCS64 callee-saved state:
// x19-x28, x29 (fp), x30 (lr), d8-d15 and sp. Frame: 176 bytes (22 slots), the layout spawn() builds for a new task in src/task_rt.cpp.
// void ys_ctx_switch(void** save_sp /*x0*/, void* new_sp /*x1*/)
// NOT RUN YET (no arm64 machine or qemu-user where this was written): it is only assembled with `clang --target=aarch64-linux-gnu`; CI on arm64 runs it.
#if defined(__aarch64__) && defined(__linux__)
    .text
    .globl ys_ctx_switch
    .type ys_ctx_switch,%function
    .p2align 2
ys_ctx_switch:
    sub  sp, sp, #176
    stp  x19, x20, [sp, #0]
    stp  x21, x22, [sp, #16]
    stp  x23, x24, [sp, #32]
    stp  x25, x26, [sp, #48]
    stp  x27, x28, [sp, #64]
    stp  x29, x30, [sp, #80]
    stp  d8,  d9,  [sp, #96]
    stp  d10, d11, [sp, #112]
    stp  d12, d13, [sp, #128]
    stp  d14, d15, [sp, #144]
    mov  x9, sp
    str  x9, [x0]
    mov  sp, x1
    ldp  x19, x20, [sp, #0]
    ldp  x21, x22, [sp, #16]
    ldp  x23, x24, [sp, #32]
    ldp  x25, x26, [sp, #48]
    ldp  x27, x28, [sp, #64]
    ldp  x29, x30, [sp, #80]
    ldp  d8,  d9,  [sp, #96]
    ldp  d10, d11, [sp, #112]
    ldp  d12, d13, [sp, #128]
    ldp  d14, d15, [sp, #144]
    add  sp, sp, #176
    ret
    .size ys_ctx_switch,.-ys_ctx_switch

// First "return" of a new task lands here (x30): x19 = argument, x20 = function.
    .globl ys_ctx_entry
    .type ys_ctx_entry,%function
    .p2align 2
ys_ctx_entry:
    mov  x0, x19
    blr  x20
    brk  #0
    .size ys_ctx_entry,.-ys_ctx_entry
    .section .note.GNU-stack,"",%progbits
#endif
