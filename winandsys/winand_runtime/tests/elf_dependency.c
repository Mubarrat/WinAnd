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

void fixture_tls_destructor(void* argument) {
    int** pair = argument;
    *pair[0] = *pair[0] * 10 + *pair[1];
}
