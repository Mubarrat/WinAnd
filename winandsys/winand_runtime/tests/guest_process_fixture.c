__attribute__((visibility("default"), noreturn)) void _start(void) {
    __asm__ volatile("ud2");
    __builtin_unreachable();
}
