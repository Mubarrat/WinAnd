int fixture_dependency_value;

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
