namespace {

struct Cleanup {
    int* result;
    ~Cleanup() { *result = 42; }
};

[[clang::noinline]] void raise_exception() { throw 17; }

[[clang::noinline]] void cross_cleanup_frame(int* result) {
    Cleanup cleanup{result};
    raise_exception();
}

} // namespace

extern "C" int fixture_catch_exception() {
    int cleanup = 0;
    try {
        cross_cleanup_frame(&cleanup);
    } catch (int value) {
        return value == 17 ? cleanup : -1;
    }
    return -1;
}
