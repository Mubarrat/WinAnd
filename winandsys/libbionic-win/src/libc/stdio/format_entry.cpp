// clang-cl has no SysV va_start on COFF. Build the guest va_list from the
// incoming registers and tail arguments, then call the fixed-signature entry.
__asm__(R"(
    .att_syntax
    .text
    .macro format_entry name, target, gp_offset, list_register
    .globl \name
    .p2align 4
    .seh_proc \name
\name:
    subq $248, %rsp
    .seh_stackalloc 248
    .seh_endprologue

    movq %rdi, 32(%rsp)
    movq %rsi, 40(%rsp)
    movq %rdx, 48(%rsp)
    movq %rcx, 56(%rsp)
    movq %r8, 64(%rsp)
    movq %r9, 72(%rsp)
    movaps %xmm0, 80(%rsp)
    movaps %xmm1, 96(%rsp)
    movaps %xmm2, 112(%rsp)
    movaps %xmm3, 128(%rsp)
    movaps %xmm4, 144(%rsp)
    movaps %xmm5, 160(%rsp)
    movaps %xmm6, 176(%rsp)
    movaps %xmm7, 192(%rsp)

    movl $\gp_offset, 208(%rsp)
    movl $48, 212(%rsp)
    leaq 256(%rsp), %rax
    movq %rax, 216(%rsp)
    leaq 32(%rsp), %rax
    movq %rax, 224(%rsp)
    leaq 208(%rsp), \list_register
    callq \target

    addq $248, %rsp
    retq
    .seh_endproc
    .endm

    format_entry bionic_snprintf, bionic_vsnprintf, 24, %rcx
    format_entry bionic_swprintf, bionic_vswprintf, 24, %rcx
    format_entry bionic_fscanf, bionic_vfscanf, 16, %rdx
    format_entry bionic_sscanf, bionic_vsscanf, 16, %rdx
    format_entry bionic_fprintf, bionic_vfprintf, 16, %rdx
    format_entry bionic_printf, bionic_vprintf, 8, %rsi
    format_entry bionic_asprintf, bionic_vasprintf, 16, %rdx
    format_entry bionic_dprintf, bionic_vdprintf, 16, %rdx
    format_entry bionic_syslog, vsyslog, 16, %rdx
    format_entry bionic_sprintf, bionic_vsprintf, 16, %rdx
    format_entry bionic_scanf, bionic_vscanf_impl, 8, %rsi
    format_entry bionic_fwprintf, bionic_vfwprintf, 16, %rdx
    format_entry bionic_wprintf, bionic_vwprintf, 8, %rsi
    format_entry bionic_fwscanf, bionic_vfwscanf, 16, %rdx
    format_entry bionic_wscanf, bionic_vwscanf, 8, %rsi
    format_entry bionic_swscanf, bionic_vswscanf, 16, %rdx
    .intel_syntax noprefix
)");
