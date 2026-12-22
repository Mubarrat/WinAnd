int fixture_dependency_value;
_Thread_local int fixture_dependency_tls = 23;

int fixture_dependency_tls_read(void) {
    return fixture_dependency_tls;
}

__attribute__((constructor)) static void initialize_dependency(void) {
    fixture_dependency_value = 19;
}

int fixture_dependency_read(void) {
    return fixture_dependency_value;
}

// An internal hidden function is absent from the exported .dynsym surface.
// WUGE must still discover and register its static code range so function
// pointers to internal guest code can be dispatched.
__attribute__((visibility("hidden"), noinline)) int fixture_hidden_global_code(void) {
    return 71;
}
__attribute__((visibility("default")))
int (*fixture_hidden_global_code_pointer)(void) = fixture_hidden_global_code;

void fixture_tls_destructor(void* argument) {
    int** pair = argument;
    *pair[0] = *pair[0] * 10 + *pair[1];
}

__attribute__((naked, visibility("default"))) int elf_patch_fixture(void) {
    __asm__("movl $17, %eax; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_gs_load_fixture(void) {
    __asm__("movq %gs:8, %rax; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_gs_store_fixture(void) {
    __asm__("movq %rsp, %gs:8; movq %rsp, %rax; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_gs_compare_fixture(void) {
    __asm__("cmpl $-1, %gs:8; sete %al; movzbl %al, %eax; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_gs_compare_wide_fixture(void) {
    __asm__("cmpq $-1, %gs:8; sete %al; movzbl %al, %eax; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_gs_compare_register_fixture(unsigned value) {
    __asm__("movl %edi, %r10d; cmpl %r10d, %gs:8; sete %al; movzbl %al, %eax; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_gs_test_fixture(void) {
    __asm__("testl $7, %gs:8; sete %al; movzbl %al, %eax; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_gs_word_load_fixture(void) {
    __asm__("movzwl %gs:8, %eax; retq");
}

__attribute__((naked, visibility("default"))) void elf_gs_word_store_fixture(unsigned value) {
    __asm__("movw %di, %gs:8; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_gs_dword_fixture(void) {
    __asm__("movl $0x89abcdef, %gs:8; movl %gs:8, %eax; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_gs_call_fixture(void) {
    __asm__("callq *%gs:8; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_gs_call_target(void) {
    __asm__("movq (%rsp), %rax; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_gs_push_fixture(void) {
    __asm__("movl $123, %r11d; pushq %gs:8; popq %rax; xorq %r11, %rax; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_gs_indexed_fixture(void) {
    __asm__("pushq %r14; movabsq $0xaabbccdd00000008, %rax; movq %gs:(%eax), %r14; "
            "movq %r14, %rax; popq %r14; retq");
}

__attribute__((naked, visibility("default"))) long elf_inline_dup_fixture(int fd) {
    __asm__("movl $32, %eax; syscall; retq");
}

__attribute__((naked, visibility("default"))) long elf_fused_getpid_fixture(void) {
    __asm__("movl $39, %eax; syscall; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_fs_guard_fixture(void) {
    __asm__("movq %fs:0x28, %rax; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_segment_base_roundtrip_fixture(void) {
    __asm__("movabsq $0x123456789abcdef0, %rax; "
            ".byte 0xf3, 0x48, 0x0f, 0xae, 0xd8; " // wrgsbase %rax
            ".byte 0xf3, 0x48, 0x0f, 0xae, 0xc8; " // rdgsbase %rax
            "retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_fs_base_roundtrip_fixture(void) {
    __asm__("movabsq $0x123456789abcdef0, %rax; "
            ".byte 0xf3, 0x48, 0x0f, 0xae, 0xd0; " // wrfsbase %rax
            ".byte 0xf3, 0x48, 0x0f, 0xae, 0xc0; " // rdfsbase %rax
            "retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_fs_self_fixture(void) {
    __asm__("movq %fs:0, %rax; retq");
}

__attribute__((naked, visibility("default"))) unsigned long elf_fs_extended_fixture(void) {
    __asm__("pushq %r12; stc; movq %fs:0x28, %r12; jnc 1f; "
            "movq %r12, %rax; popq %r12; retq; 1: xorq %rax, %rax; popq %r12; retq");
}
