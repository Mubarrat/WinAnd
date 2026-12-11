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

__attribute__((naked, noreturn, visibility("default"))) void _start(void) {
    __asm__ volatile(
        "mov %%rsp, %%rdi\n"
        "xor %%esi, %%esi\n"
        "lea main(%%rip), %%rdx\n"
        "xor %%ecx, %%ecx\n"
        "call __libc_init\n"
        "ud2\n"
        : : : "memory");
}
