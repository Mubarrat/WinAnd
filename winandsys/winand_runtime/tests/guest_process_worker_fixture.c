extern void __libc_init(void* raw_args, void* on_exit,
    int (*main_fn)(int, char**, char**), void* reserved) __attribute__((noreturn));

__attribute__((used, visibility("hidden")))
static int guest_main(int argc, char** argv, char** envp) {
    if (argc != 2 || !argv[0] || argv[0][0] != '/' ||
        !argv[1] || argv[1][0] != 'x' || !envp || !envp[0] ||
        envp[0][0] != 'W' || envp[1] != 0)
        return 72;
    return 73;
}

__attribute__((naked, noreturn, visibility("default"))) void _start(void) {
    __asm__ volatile(
        "mov %%rsp, %%rdi\n"
        "xor %%esi, %%esi\n"
        "lea guest_main(%%rip), %%rdx\n"
        "xor %%ecx, %%ecx\n"
        "call __libc_init\n"
        "ud2\n"
        : : : "memory");
}
