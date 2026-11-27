int fixture_dependency_value;

__attribute__((constructor)) static void initialize_dependency(void) {
    fixture_dependency_value = 19;
}

int fixture_dependency_read(void) {
    return fixture_dependency_value;
}
