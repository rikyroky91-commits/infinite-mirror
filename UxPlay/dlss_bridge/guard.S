/*
 * Infinite Mirror - unsigned im_guarded_call (void *fn, void *const args[5], unsigned long *code)
 *
 * Calls fn(args[0..4]) (integer arguments, Windows x64 convention) and returns its result. If it raises an
 * exception, stores the code and returns IM_NR_CRASHED. In C this would be __try / __except, which GCC lacks:
 * this is the unwind information that compilers with it generate.
 *
 * This program is free software; you can redistribute it and/or modify it under the terms of the
 * GNU General Public License as published by the Free Software Foundation; either version 3 of the
 * License, or (at your option) any later version.
 */
    .text
    .globl im_guarded_call
    .def im_guarded_call; .scl 2; .type 32; .endef
    .seh_proc im_guarded_call
im_guarded_call:
    pushq   %rbx
    .seh_pushreg %rbx
    subq    $64, %rsp
    .seh_stackalloc 64
    .seh_endprologue
    movq    %r8, 56(%rsp)               /* code, for the handler */
    movq    %rcx, %rax
    movq    %rdx, %r10
    movq    32(%r10), %r11
    movq    %r11, 32(%rsp)              /* fifth argument */
    movq    24(%r10), %r9
    movq    16(%r10), %r8
    movq    8(%r10), %rdx
    movq    0(%r10), %rcx
.Ltry:
    call    *%rax
    nop
.Ltry_end:
.Lleave:
    addq    $64, %rsp
    popq    %rbx
    ret
.Lexcept:                               /* the filter has stored the code */
    movl    $0xE00000FF, %eax
    jmp     .Lleave
    .seh_handler __C_specific_handler, @except
    .seh_handlerdata
    .long   1
    .rva    .Ltry
    .rva    .Ltry_end
    .rva    im_guard_filter
    .rva    .Lexcept
    .text
    .seh_endproc

/* int filter (EXCEPTION_POINTERS *info, void *frame): stores the code, takes every exception */
    .globl im_guard_filter
    .def im_guard_filter; .scl 2; .type 32; .endef
im_guard_filter:
    movq    (%rcx), %rax                /* info->ExceptionRecord */
    movl    (%rax), %eax                /* ->ExceptionCode */
    movq    56(%rdx), %r8               /* code, in the frame above */
    movl    %eax, (%r8)
    movl    $1, %eax                    /* EXCEPTION_EXECUTE_HANDLER */
    ret
