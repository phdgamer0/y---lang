// UNTESTED on real hardware: only assembled (clang --target=aarch64-linux-gnu). Not built by CMake yet.
// void ys_ctx_switch(void** save_sp /*x0*/, void* new_sp /*x1*/)
// AAPCS64: callee-saved x19-x30 (x29 fp, x30 lr), d8-d15, plus FPCR.
    .text
    .globl ys_ctx_switch
    .type ys_ctx_switch,%function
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
    mrs  x2, fpcr
    str  x2, [sp, #160]
    mov  x3, sp
    str  x3, [x0]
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
    ldr  x2, [sp, #160]
    msr  fpcr, x2
    add  sp, sp, #176
    ret
    .size ys_ctx_switch,.-ys_ctx_switch

// x19 = function, x20 = argument (placed in the initial frame by start()).
    .globl ys_ctx_entry
    .type ys_ctx_entry,%function
ys_ctx_entry:
    mov  x0, x20
    blr  x19
    brk  #0
    .size ys_ctx_entry,.-ys_ctx_entry
    .section .note.GNU-stack,"",%progbits
