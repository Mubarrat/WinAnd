static int bias = 7;
static int* volatile value = &bias;

#ifndef WINAND_BIONIC_FIXTURE
__attribute__((visibility("default"), naked)) int fixture_fault(const void* address) {
    __asm__("movl (%rdi), %eax\n\tretq");
}

extern int fixture_dependency_value;
extern int fixture_dependency_read(void);
extern int fixture_optional(void) __attribute__((weak));
static int initialized;

__attribute__((constructor)) static void initialize_fixture(void) {
    initialized = fixture_dependency_value + fixture_dependency_read();
    if (fixture_optional) initialized += fixture_optional();
}

__attribute__((visibility("default"))) int fixture_init_result(void) {
    return initialized;
}

__attribute__((visibility("default"), tls_model("global-dynamic")))
_Thread_local int fixture_tls_value = 40;

__attribute__((visibility("default"), tls_model("global-dynamic"), aligned(32)))
_Thread_local int fixture_tls_zero;

__attribute__((visibility("default"))) int fixture_tls_step(void) {
    if (fixture_tls_zero == 0 && ((__UINTPTR_TYPE__)&fixture_tls_zero % 32) == 0) {
        fixture_tls_zero = 1;
        return ++fixture_tls_value;
    }
    return ++fixture_tls_value + fixture_tls_zero;
}
#endif

#ifdef WINAND_BIONIC_FIXTURE
extern __SIZE_TYPE__ strlcpy(char*, const char*, __SIZE_TYPE__);
extern unsigned long getauxval(unsigned long);
extern double hypot(double, double);
extern float fmaf(float, float, float);
extern int isalpha(int);
extern int tolower_l(int, void*);
extern const char* _ctype_;
struct guest_stream;
extern struct guest_stream *stdin, *stdout, *stderr;
extern int fileno(struct guest_stream*);
extern int fflush(struct guest_stream*);
struct AStatsEvent;
extern struct AStatsEvent* AStatsEvent_obtain(void);
extern void AStatsEvent_writeInt64(struct AStatsEvent*, long long);
extern int AStatsEvent_write(struct AStatsEvent*);
extern void AStatsEvent_release(struct AStatsEvent*);
#endif

__attribute__((visibility("default"))) int fixture_answer(int tens, int ones) {
#ifdef WINAND_BIONIC_FIXTURE
    char buffer[3];
    if (strlcpy(buffer, "abc", sizeof(buffer)) != 3 ||
        buffer[0] != 'a' || buffer[1] != 'b' || buffer[2] != 0)
        return 93;
    if (getauxval(6) < 4096)
        return 96;
    if (hypot((double)tens, (double)ones) < 5.83 ||
        fmaf((float)tens, (float)ones, 2.0f) != 17.0f)
        return 97;
    struct AStatsEvent* event = AStatsEvent_obtain();
    if (!event) return 98;
    AStatsEvent_writeInt64(event, 0x123456789LL);
    const int status = AStatsEvent_write(event);
    AStatsEvent_release(event);
    if (status != 0) return 99;
    if (!isalpha(tens + 'A') || isalpha(0xe9) || tolower_l('A' + ones, 0) != 'a' + ones ||
        (unsigned char)_ctype_['A' + 1] != 0x41 || _ctype_[0] != 0)
        return 100;
    if (!stdin || !stdout || !stderr || fileno(stdin) != 0 || fileno(stdout) != 1 ||
        fileno(stderr) != 2 || fflush(stderr) != 0)
        return 101;
#endif
    return tens * 10 + ones + *value;
}
