#pragma once

#include <stdint.h>
#include "export.h"

typedef uint32_t tcflag_t;
typedef uint8_t cc_t;

#define NCCS 19
#define VINTR 0
#define VERASE 2
#define VEOF 4
#define VTIME 5
#define VMIN 6
#define OPOST 0x00001U
#define ISIG 0x00001U
#define ICANON 0x00002U
#define ECHO 0x00008U
#define B38400 0x0000fU
#define CS8 0x00030U
#define CREAD 0x00080U
#define CLOCAL 0x00800U
#define TCSANOW 0
#define TCSADRAIN 1
#define TCSAFLUSH 2
#define TCIFLUSH 0
#define TCOFLUSH 1
#define TCIOFLUSH 2

struct termios {
    tcflag_t c_iflag, c_oflag, c_cflag, c_lflag;
    cc_t c_line;
    cc_t c_cc[NCCS];
};

#ifdef __cplusplus
extern "C" {
#endif
BIONIC_API int tcgetattr(int fd, struct termios* attributes);
BIONIC_API int tcsetattr(int fd, int action, const struct termios* attributes);
BIONIC_API int tcflush(int fd, int queue);
BIONIC_API int tcdrain(int fd);
BIONIC_API int tcsendbreak(int fd, int duration);
#ifdef __cplusplus
}
#endif
