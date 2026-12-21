static int bias = 7;
static int* volatile value = &bias;

#ifndef WINAND_BIONIC_FIXTURE
__attribute__((visibility("default"), naked)) int fixture_fault(const void* address) {
    __asm__("movl (%rdi), %eax\n\tretq");
}

extern __attribute__((visibility("hidden"))) __UINTPTR_TYPE__ fixture_read_stack_guard(void);

__asm__(".pushsection .text.fixture_read_stack_guard,\"ax\",@progbits\n"
        ".balign 4096\n"
        ".space 4090, 0x90\n"
        ".type fixture_read_stack_guard,@function\n"
        "fixture_read_stack_guard:\n"
        "movq %fs:0x28, %rax\n"
        "retq\n"
        ".size fixture_read_stack_guard, .-fixture_read_stack_guard\n"
        ".popsection\n");

__attribute__((visibility("default"))) int fixture_stack_guard(void (*transition)(void)) {
    __UINTPTR_TYPE__ before, after;
    __asm__ volatile("movq %%fs:0x28, %0" : "=r"(before));
    transition();
    after = fixture_read_stack_guard();
    __UINTPTR_TYPE__ self;
    __asm__ volatile("movq %%fs:0, %0" : "=r"(self));
    return before != 0 && before == after && self != 0 &&
           ((__UINTPTR_TYPE__*)self)[5] == before;
}

extern int fixture_dependency_value;
extern int fixture_dependency_read(void);
// Exercise lazy static-ELF publication of a Linux SYSCALL site. The runtime
// must replace it with the registered UD2 gateway before entering the shadow.
__attribute__((visibility("default"), naked)) long fixture_dependency_getpid(void) {
    __asm__("movl $39, %eax\n\tsyscall\n\tretq");
}
extern _Thread_local int fixture_dependency_tls;
extern int fixture_dependency_tls_read(void);
__attribute__((visibility("default"))) int fixture_imported_tls_step(void) {
    ++fixture_dependency_tls;
    return fixture_dependency_tls_read();
}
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
extern unsigned char __sF[];
extern void __cfi_slowpath(unsigned long, void*);
static volatile int guest_cfi_checked;
static volatile int guest_cfi_data_checked;
static void guest_cfi_target(void) {}
static const unsigned char guest_cfi_data_target[] = {0};
__attribute__((visibility("default"))) void __cfi_check(unsigned long type, void* target, void* diagnostic) {
    if (type == 42 && target == (void*)&guest_cfi_target && !diagnostic)
        guest_cfi_checked = 1;
    if (type == 43 && target == (void*)guest_cfi_data_target && !diagnostic)
        guest_cfi_data_checked = 1;
}
extern int fileno(struct guest_stream*);
extern int fflush(struct guest_stream*);
extern int vsnprintf(char*, __SIZE_TYPE__, const char*, __builtin_va_list);
extern int snprintf(char*, __SIZE_TYPE__, const char*, ...);
extern int sscanf(const char*, const char*, ...);
extern int vsscanf(const char*, const char*, __builtin_va_list);
extern int fprintf(struct guest_stream*, const char*, ...);
extern int printf(const char*, ...);
extern int asprintf(char**, const char*, ...);
extern long strtoimax(const char*, char**, int);
extern char* strcpy(char*, const char*);
extern char* strcat(char*, const char*);
extern void free(void*);
extern int swprintf(__WCHAR_TYPE__*, __SIZE_TYPE__, const __WCHAR_TYPE__*, ...);
extern int rand_r(unsigned*);
extern struct guest_stream* fopen(const char*, const char*);
extern int fclose(struct guest_stream*);
extern __attribute__((returns_twice)) int setjmp(long*);
extern __attribute__((noreturn)) void longjmp(long*, int);

static int check_guest_nonlocal_jump(void) {
    long saved[11];
    const int result = setjmp(saved);
    if (!result) longjmp(saved, 0);
    return result == 1;
}

static int format_guest(char* out, __SIZE_TYPE__ size, const char* text, ...) {
    __builtin_va_list args;
    __builtin_va_start(args, text);
    const int result = vsnprintf(out, size, text, args);
    __builtin_va_end(args);
    return result;
}

static int check_guest_format(void) {
    char output[32];
    const char expected[] = "4294967297/2/3/4/    1.25/ok";
    const int written = format_guest(output, sizeof(output), "%ld/%d/%d/%d/%*.*f/%s",
                                     4294967297L, 2, 3, 4, 8, 2, 1.25, "ok");
    if (written != sizeof(expected) - 1) return 0;
    for (__SIZE_TYPE__ i = 0; i < sizeof(expected); ++i)
        if (output[i] != expected[i]) return 0;
    char truncated[4];
    return format_guest(truncated, sizeof(truncated), "%s", "hello") == 5 &&
        truncated[0] == 'h' && truncated[1] == 'e' && truncated[2] == 'l' && truncated[3] == 0;
}

static int check_direct_format(void) {
    char output[32];
    const char expected[] = "1/2/3/4/1.25/end";
    const int written = snprintf(output, sizeof(output), "%d/%d/%d/%d/%.2f/%s",
                                 1, 2, 3, 4, 1.25, "end");
    if (written != sizeof(expected) - 1) return 0;
    for (__SIZE_TYPE__ i = 0; i < sizeof(expected); ++i)
        if (output[i] != expected[i]) return 0;
    struct guest_stream* sink = fopen("/dev/null", "w");
    if (!sink) return 0;
    const int printed = fprintf(sink, "%s/%d/%.1f", "ok", 42, 1.5);
    return fclose(sink) == 0 && printed == 9;
}

static int scan_guest(const char* input, const char* format, ...) {
    __builtin_va_list args;
    __builtin_va_start(args, format);
    const int result = vsscanf(input, format, args);
    __builtin_va_end(args);
    return result;
}

static int check_guest_scan(void) {
    /* Arrange */
    long wide = 0, consumed = -1;
    int first = 0, second = 0, third = 0;
    double fraction = 0;
    char text[4] = {0};

    /* Act */
    const int direct = sscanf("4294967297 1 2 3 skip 1.5 yes!", "%ld%d%d%d%*s%lf %3[a-z]%ln",
                              &wide, &first, &second, &third, &fraction, text, &consumed);
    const int forwarded = scan_guest("10%", "%d%%", &first);

    /* Assert */
    return direct == 6 && wide == 4294967297L && forwarded == 1 && first == 10 &&
        second == 2 && third == 3 && fraction == 1.5 && text[0] == 'y' && text[2] == 's' &&
        text[3] == 0 && consumed == 29 && sscanf("", "%d", &first) == -1 &&
        sscanf("x", "%d", &first) == 0;
}

static int check_guest_rand_r(void) {
    /* Arrange */
    unsigned seed = 1;

    /* Act */
    const int first = rand_r(&seed);
    const int second = rand_r(&seed);

    /* Assert */
    return first == 1103527590 && second == 377401575 && seed == 2524885223u;
}

static int check_guest_allocating_format(void) {
    /* Arrange */
    char input[16];
    char* output = 0;
    char* end = 0;
    strcpy(input, "429496");
    strcat(input, "7297!");

    /* Act */
    const long value = strtoimax(input, &end, 10);
    const int count = asprintf(&output, "%ld%c", value, *end);

    /* Assert */
    int same = count == 11 && output != 0;
    for (int i = 0; same && i <= count; ++i) same = input[i] == output[i];
    free(output);
    return same;
}

static int check_guest_wide_format(void) {
    /* Arrange */
    __WCHAR_TYPE__ result[16];
    __WCHAR_TYPE__ truncated[2];

    /* Act */
    const int count = swprintf(result, 16, L"%3.1ls/%ld/%lc", L"\U0001f600x", 42L, 0x03a9);
    const int overflow = swprintf(truncated, 2, L"abc");

    /* Assert */
    return count == 8 && result[0] == ' ' && result[1] == ' ' &&
        result[2] == 0x1f600 && result[3] == '/' && result[4] == '4' &&
        result[5] == '2' && result[6] == '/' && result[7] == 0x03a9 &&
        result[8] == 0 && overflow == -1;
}
struct AStatsEvent;
extern struct AStatsEvent* AStatsEvent_obtain(void);
extern void AStatsEvent_writeInt64(struct AStatsEvent*, long long);
extern void AStatsEvent_writeString(struct AStatsEvent*, const char*);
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
    AStatsEvent_writeString(event, "WinAnd");
    const int status = AStatsEvent_write(event);
    AStatsEvent_release(event);
    if (status != 0) return 99;
    if (!isalpha(tens + 'A') || isalpha(0xe9) || tolower_l('A' + ones, 0) != 'a' + ones ||
        (unsigned char)_ctype_['A' + 1] != 0x41 || _ctype_[0] != 0)
        return 100;
    if (!stdin || !stdout || !stderr || fileno(stdin) != 0 || fileno(stdout) != 1 ||
        fileno(stderr) != 2 || fflush(stderr) != 0)
        return 101;
    if ((void*)stdin != __sF || (void*)stdout != __sF + 152 || (void*)stderr != __sF + 304 ||
        fileno((struct guest_stream*)(__sF + 304)) != 2 || __sF[324] != 2)
        return 115;
    if (!check_guest_format()) return 102;
    __cfi_slowpath(42, (void*)&guest_cfi_target);
    if (!guest_cfi_checked) return 116;
    __cfi_slowpath(43, (void*)guest_cfi_data_target);
    if (!guest_cfi_data_checked) return 117;
    if (!check_guest_nonlocal_jump()) return 114;
    if (!check_direct_format()) return 103;
    if (!check_guest_scan()) return 109;
    if (!check_guest_rand_r()) return 110;
    if (!check_guest_allocating_format()) return 113;
    if (!check_guest_wide_format()) return 112;
    if (printf("%.*s", 0, "unused") != 0) return 111;
#endif
    return tens * 10 + ones + *value;
}
