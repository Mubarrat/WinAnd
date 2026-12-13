#pragma once
/* WinAnd tar header layout (ustar). */
#include <stddef.h>
struct bionic_tar_header { char name[100]; char mode[8]; char uid[8]; char gid[8]; char size[12]; char mtime[12]; char chksum[8]; char typeflag; char linkname[100]; char magic[6]; };
