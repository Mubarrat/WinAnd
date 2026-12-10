__attribute__((visibility("default")))
void* eglGetProcAddress(const char* name) {
    (void)name;
    return (void*)0x1234;
}

__attribute__((visibility("default")))
void* glMapBufferRange(void) {
    return (void*)0x5678;
}
