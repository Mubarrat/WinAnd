__attribute__((used)) static int main(int argc, char** argv, char** envp) {
    if (argc == 2) {
        if (!argv[0] || argv[0][0] != '/' || !argv[1] || argv[1][0] != 'x') return 72;
        if (!envp || !envp[0] || envp[0][0] != 'W' || envp[1] != 0) return 74;
    } else if (argc == 17) {
        if (!argv[1] || argv[1][0] != '-' || !argv[16] || argv[16][0] != '-') return 72;
        if (!envp || !envp[0] || envp[0][0] != 'W' || envp[9] != 0) return 74;
    } else {
        return 71;
    }
    return 73;
}

extern int winand_test_host_thread_id(void);
extern unsigned long long winand_test_host_fs_base(void);
extern unsigned long long winand_test_host_gs_base(void);

__attribute__((naked, noreturn, visibility("default"))) void _start(void) {
    __asm__ volatile(
        // The static TLS plan must translate these operations into guest
        // state. Host FS/GS bases must remain unchanged while the readbacks
        // observe their guest-owned values.
        "call winand_test_host_fs_base\n"
        "mov %%rax, %%r13\n"
        "call winand_test_host_gs_base\n"
        "mov %%rax, %%r15\n"
        ".byte 0xf3, 0x4d, 0x0f, 0xae, 0xc6\n" // rdfsbase r14
        "mov $0x23456000, %%rax\n"
        ".byte 0xf3, 0x48, 0x0f, 0xae, 0xd0\n" // wrfsbase rax
        ".byte 0xf3, 0x48, 0x0f, 0xae, 0xc0\n" // rdfsbase rax
        "cmp $0x23456000, %%rax\n"
        "jne 1f\n"
        "call winand_test_host_fs_base\n"
        "cmp $-1, %%rax\n"
        "je 2f\n"
        "cmp %%r13, %%rax\n"
        "jne 1f\n"
        "2:\n"
        ".byte 0xf3, 0x4d, 0x0f, 0xae, 0xd6\n" // wrfsbase r14
        ".byte 0xf3, 0x49, 0x0f, 0xae, 0xc4\n" // rdgsbase r12
        "mov $0x12345000, %%rax\n"
        ".byte 0xf3, 0x48, 0x0f, 0xae, 0xd8\n" // wrgsbase rax
        ".byte 0xf3, 0x48, 0x0f, 0xae, 0xc8\n" // rdgsbase rax
        "cmp $0x12345000, %%rax\n"
        "jne 1f\n"
        "call winand_test_host_gs_base\n"
        "cmp $-1, %%rax\n"
        "je 3f\n"
        "cmp %%r15, %%rax\n"
        "jne 1f\n"
        "3:\n"
        "call winand_test_host_thread_id\n"
        "test %%eax, %%eax\n"
        "jz 1f\n"
        ".byte 0xf3, 0x49, 0x0f, 0xae, 0xdc\n" // wrgsbase r12
        "mov %%rsp, %%rdi\n"
        "xor %%esi, %%esi\n"
        "lea main(%%rip), %%rdx\n"
        "xor %%ecx, %%ecx\n"
        "call __libc_init\n"
        "1:\n"
        "ud2\n"
        : : : "memory");
}
