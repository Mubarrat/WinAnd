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
extern int vsnprintf(char*, __SIZE_TYPE__, const char*, __builtin_va_list);
extern int snprintf(char*, __SIZE_TYPE__, const char*, ...);
extern int sscanf(const char*, const char*, ...);
extern int vsscanf(const char*, const char*, __builtin_va_list);
extern int fprintf(struct guest_stream*, const char*, ...);
extern int printf(const char*, ...);
extern int rand_r(unsigned*);
extern struct guest_stream* fopen(const char*, const char*);
extern int fclose(struct guest_stream*);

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
    if (!check_guest_format()) return 102;
    if (!check_direct_format()) return 103;
    if (!check_guest_scan()) return 109;
    if (!check_guest_rand_r()) return 110;
    if (printf("%.*s", 0, "unused") != 0) return 111;
#endif
    return tens * 10 + ones + *value;
}
