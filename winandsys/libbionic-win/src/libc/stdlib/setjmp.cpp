#include "libc/signal.h"
#include "libc/stdlib.h"
#include "libc/sys/random.h"

namespace {
uint64_t jump_cookie() {
    thread_local const uint64_t cookie = [] {
        uint64_t value = 0;
        if (getrandom(&value, sizeof(value), 0) != sizeof(value)) bionic_abort();
        return value & ~uint64_t{1};
    }();
    return cookie;
}

uint64_t checksum(const uint64_t* words) {
    uint64_t sum = 0;
    for (int i = 0; i < 10; ++i) sum ^= words[i];
    return sum;
}
}

extern "C" BIONIC_CALL void bionic_seal_jmp(uint64_t* words, int save_mask) {
    const auto cookie = jump_cookie();
    for (int i = 0; i < 8; ++i) words[i] ^= cookie;
    words[8] = cookie | (save_mask != 0);
    words[9] = 0;
    if (save_mask && sigprocmask64(BIONIC_SIG_SETMASK, nullptr, &words[9]) != 0) bionic_abort();
    words[10] = checksum(words);
}

extern "C" BIONIC_CALL uint64_t bionic_check_jmp(const uint64_t* words) {
    const auto cookie = jump_cookie();
    if ((words[8] & ~uint64_t{1}) != cookie || checksum(words) != words[10]) bionic_abort();
    if ((words[8] & 1) && sigprocmask64(BIONIC_SIG_SETMASK, &words[9], nullptr) != 0) bionic_abort();
    return cookie;
}

// The guest buffer uses Bionic's x86-64 register, cookie, mask, and checksum slots.
__asm__(R"(
    .att_syntax
    .text
    .globl bionic_setjmp, bionic__setjmp, bionic_sigsetjmp, bionic_longjmp
bionic_setjmp:
    movl $1, %esi
    jmp bionic_sigsetjmp
bionic__setjmp:
    xorl %esi, %esi
    jmp bionic_sigsetjmp
    .seh_proc bionic_sigsetjmp
bionic_sigsetjmp:
    subq $8, %rsp
    .seh_stackalloc 8
    .seh_endprologue
    movq %rbx, 0(%rdi)
    movq %rbp, 8(%rdi)
    movq %r12, 16(%rdi)
    movq %r13, 24(%rdi)
    movq %r14, 32(%rdi)
    movq %r15, 40(%rdi)
    leaq 8(%rsp), %rax
    movq %rax, 48(%rdi)
    movq (%rax), %rax
    movq %rax, 56(%rdi)
    callq bionic_seal_jmp
    xorl %eax, %eax
    addq $8, %rsp
    retq
    .seh_endproc

    .seh_proc bionic_longjmp
bionic_longjmp:
    subq $24, %rsp
    .seh_stackalloc 24
    .seh_endprologue
    movq %rdi, 0(%rsp)
    movq %rsi, 8(%rsp)
    callq bionic_check_jmp
    movq 0(%rsp), %rdi
    movl 8(%rsp), %esi
    movq %rax, %rcx
    movq 0(%rdi), %rbx
    xorq %rcx, %rbx
    movq 8(%rdi), %rbp
    xorq %rcx, %rbp
    movq 16(%rdi), %r12
    xorq %rcx, %r12
    movq 24(%rdi), %r13
    xorq %rcx, %r13
    movq 32(%rdi), %r14
    xorq %rcx, %r14
    movq 40(%rdi), %r15
    xorq %rcx, %r15
    movq 48(%rdi), %rdx
    xorq %rcx, %rdx
    movq 56(%rdi), %r11
    xorq %rcx, %r11
    leaq 8(%rdx), %rsp
    movl $1, %eax
    testl %esi, %esi
    cmovnzl %esi, %eax
    jmpq *%r11
    .seh_endproc
    .intel_syntax noprefix
)");
