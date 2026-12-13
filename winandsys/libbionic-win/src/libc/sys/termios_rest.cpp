#include "libc/errno.h"
#include "libc/termios.h"

#include <cstdint>
#include <cstring>

namespace {
struct TermiosLayout {
    uint32_t c_iflag, c_oflag, c_cflag, c_lflag;
    unsigned char c_line;
    unsigned char c_cc[32];
    uint32_t c_ispeed, c_ospeed;
};
TermiosLayout* layout(void* termios) { return static_cast<TermiosLayout*>(termios); }
constexpr uint32_t kSpeedMask = 0xF;
} // namespace

extern "C" BIONIC_CALL uint32_t bionic_cfgetispeed(const void* termios) {
    return termios ? layout(const_cast<void*>(termios))->c_ispeed & kSpeedMask : 0;
}
extern "C" BIONIC_CALL uint32_t bionic_cfgetospeed(const void* termios) {
    return termios ? layout(const_cast<void*>(termios))->c_ospeed & kSpeedMask : 0;
}
extern "C" BIONIC_CALL int bionic_cfsetispeed(void* termios, uint32_t speed) {
    if (!termios) { errno = 14; return -1; }
    auto* value = layout(termios);
    value->c_ispeed = (value->c_ispeed & ~kSpeedMask) | (speed & kSpeedMask);
    value->c_cflag = (value->c_cflag & ~0x1000u) | ((speed & kSpeedMask) << 0);
    return 0;
}
extern "C" BIONIC_CALL int bionic_cfsetospeed(void* termios, uint32_t speed) {
    if (!termios) { errno = 14; return -1; }
    auto* value = layout(termios);
    value->c_ospeed = (value->c_ospeed & ~kSpeedMask) | (speed & kSpeedMask);
    return 0;
}
extern "C" BIONIC_CALL int bionic_cfsetspeed(void* termios, uint32_t speed) {
    if (bionic_cfsetispeed(termios, speed) != 0) return -1;
    return bionic_cfsetospeed(termios, speed);
}
extern "C" BIONIC_CALL void bionic_cfmakeraw(void* termios) {
    if (!termios) return;
    auto* value = layout(termios);
    value->c_iflag &= ~(0x0001u | 0x0002u | 0x0010u | 0x0020u | 0x0040u | 0x0100u | 0x0400u); // BRKINT ICRNL INPCK ISTRIP IXON OCRNL IMAXBEL-ish
    value->c_oflag &= ~0x0001u; // OPOST
    value->c_lflag &= ~(0x0008u | 0x0002u | 0x0001u | 0x8000u); // ECHO ICANON ISIG IEXTEN
    value->c_cflag &= ~(0x0100u | 0x0030u); // PARENB CSIZE
    value->c_cflag |= 0x0030u; // CS8
    value->c_cc[6] = 1; // VMIN
    value->c_cc[5] = 0; // VTIME
}
extern "C" BIONIC_CALL int bionic_tcflow(int fd, int action) {
    (void)fd; (void)action;
    return 0;
}
extern "C" BIONIC_CALL int bionic_tcgetpgrp(int fd) {
    (void)fd;
    errno = 25;
    return -1;
}
extern "C" BIONIC_CALL int bionic_tcsetpgrp(int fd, int group) {
    (void)fd; (void)group;
    errno = 25;
    return -1;
}
extern "C" BIONIC_CALL int bionic_tcgetsid(int fd) {
    (void)fd;
    errno = 25;
    return -1;
}
extern "C" BIONIC_CALL int bionic_tcgetwinsize(int fd, void* winsize) {
    (void)fd; (void)winsize;
    errno = 25;
    return -1;
}
extern "C" BIONIC_CALL int bionic_tcsetwinsize(int fd, const void* winsize) {
    (void)fd; (void)winsize;
    errno = 25;
    return -1;
}
