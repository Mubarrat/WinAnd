extern long long winand_egl_abi_probe(long long, long long, long long, long long,
                                      long long, double);

__attribute__((visibility("default")))
long long guest_abi_bridge_fixture(long long a, long long b, long long c,
                                   long long d, long long e, double f) {
    return winand_egl_abi_probe(a, b, c, d, e, f);
}
