#include "libc/stdio.h"
#include "libc/errno.h"

#include <cstdint>

// BSD stdio internals exported by AOSP libc.map.txt. WinAnd streams are
// host-backed; these provide the observable predicates and flush hooks.

extern "C" BIONIC_CALL size_t bionic___fbufsize(bionic_stream* stream) {
    (void)stream;
    return 4096;
}
extern "C" BIONIC_CALL int bionic___flbf(bionic_stream* stream) {
    (void)stream;
    return 0;
}
extern "C" BIONIC_CALL size_t bionic___fpending(bionic_stream* stream) {
    (void)stream;
    return 0;
}
extern "C" BIONIC_CALL int bionic___fpurge(bionic_stream* stream) {
    if (stream) bionic_clearerr(stream);
    return 0;
}
extern "C" BIONIC_CALL int bionic___freadable(bionic_stream* stream) {
    return stream ? 1 : 0;
}
extern "C" BIONIC_CALL size_t bionic___freadahead(bionic_stream* stream) {
    (void)stream;
    return 0;
}
extern "C" BIONIC_CALL int bionic___freading(bionic_stream* stream) {
    return stream ? 1 : 0;
}
extern "C" BIONIC_CALL int bionic___fseterr(bionic_stream* stream) {
    (void)stream;
    return 0;
}
extern "C" BIONIC_CALL int bionic___fwritable(bionic_stream* stream) {
    return stream ? 1 : 0;
}
extern "C" BIONIC_CALL int bionic___fwriting(bionic_stream* stream) {
    (void)stream;
    return 0;
}
extern "C" BIONIC_CALL int bionic___sflush(bionic_stream* stream) {
    return stream ? bionic_fflush(stream) : -1;
}
extern "C" BIONIC_CALL int bionic__flushlbf(bionic_stream* stream) {
    return stream ? bionic_fflush(stream) : -1;
}
extern "C" BIONIC_CALL int bionic___fsetlocking(bionic_stream* stream, int type);
extern "C" BIONIC_CALL int bionic_flushlbf_alias(bionic_stream* stream) { return bionic__flushlbf(stream); }
