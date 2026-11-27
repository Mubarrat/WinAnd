/*
 * Copyright (C) 2023 The Android Open Source Project
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *  * Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 *  * Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in
 *    the documentation and/or other materials provided with the
 *    distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS
 * FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE
 * COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING,
 * BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS
 * OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED
 * AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT
 * OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * This header is used to define error constants and names;
 * it might be included several times.
 */

#ifndef __BIONIC_ERRDEF
#error __BIONIC_ERRDEF not defined
#endif

__BIONIC_ERRDEF(0, "0", "Success")
__BIONIC_ERRDEF(1, "EPERM", "Operation not permitted")
__BIONIC_ERRDEF(2, "ENOENT", "No such file or directory")
__BIONIC_ERRDEF(3, "ESRCH", "No such process")
__BIONIC_ERRDEF(4, "EINTR", "Interrupted system call")
__BIONIC_ERRDEF(5, "EIO", "I/O error")
__BIONIC_ERRDEF(6, "ENXIO", "No such device or address")
__BIONIC_ERRDEF(7, "E2BIG", "Argument list too long")
__BIONIC_ERRDEF(8, "ENOEXEC", "Exec format error")
__BIONIC_ERRDEF(9, "EBADF", "Bad file descriptor")
__BIONIC_ERRDEF(10, "ECHILD", "No child processes")
__BIONIC_ERRDEF(11, "EAGAIN", "Try again")
__BIONIC_ERRDEF(12, "ENOMEM", "Out of memory")
__BIONIC_ERRDEF(13, "EACCES", "Permission denied")
__BIONIC_ERRDEF(14, "EFAULT", "Bad address")
__BIONIC_ERRDEF(15, "ENOTBLK", "Block device required")
__BIONIC_ERRDEF(16, "EBUSY", "Device or resource busy")
__BIONIC_ERRDEF(17, "EEXIST", "File exists")
__BIONIC_ERRDEF(18, "EXDEV", "Cross-device link")
__BIONIC_ERRDEF(19, "ENODEV", "No such device")
__BIONIC_ERRDEF(20, "ENOTDIR", "Not a directory")
__BIONIC_ERRDEF(21, "EISDIR", "Is a directory")
__BIONIC_ERRDEF(22, "EINVAL", "Invalid argument")
__BIONIC_ERRDEF(23, "ENFILE", "File table overflow")
__BIONIC_ERRDEF(24, "EMFILE", "Too many open files")
__BIONIC_ERRDEF(25, "ENOTTY", "Inappropriate ioctl for device")
__BIONIC_ERRDEF(26, "ETXTBSY", "Text file busy")
__BIONIC_ERRDEF(27, "EFBIG", "File too large")
__BIONIC_ERRDEF(28, "ENOSPC", "No space left on device")
__BIONIC_ERRDEF(29, "ESPIPE", "Illegal seek")
__BIONIC_ERRDEF(30, "EROFS", "Read-only file system")
__BIONIC_ERRDEF(31, "EMLINK", "Too many links")
__BIONIC_ERRDEF(32, "EPIPE", "Broken pipe")
__BIONIC_ERRDEF(33, "EDOM", "Math argument out of domain of func")
__BIONIC_ERRDEF(34, "ERANGE", "Math result not representable")
__BIONIC_ERRDEF(35, "EDEADLK", "Resource deadlock would occur")
__BIONIC_ERRDEF(36, "ENAMETOOLONG", "File name too long")
__BIONIC_ERRDEF(37, "ENOLCK", "No record locks available")
__BIONIC_ERRDEF(38, "ENOSYS", "Function not implemented")
__BIONIC_ERRDEF(39, "ENOTEMPTY", "Directory not empty")
__BIONIC_ERRDEF(40, "ELOOP", "Too many symbolic links encountered")
__BIONIC_ERRDEF(42, "ENOMSG", "No message of desired type")
__BIONIC_ERRDEF(43, "EIDRM", "Identifier removed")
__BIONIC_ERRDEF(44, "ECHRNG", "Channel number out of range")
__BIONIC_ERRDEF(45, "EL2NSYNC", "Level 2 not synchronized")
__BIONIC_ERRDEF(46, "EL3HLT", "Level 3 halted")
__BIONIC_ERRDEF(47, "EL3RST", "Level 3 reset")
__BIONIC_ERRDEF(48, "ELNRNG", "Link number out of range")
__BIONIC_ERRDEF(49, "EUNATCH", "Protocol driver not attached")
__BIONIC_ERRDEF(50, "ENOCSI", "No CSI structure available")
__BIONIC_ERRDEF(51, "EL2HLT", "Level 2 halted")
__BIONIC_ERRDEF(52, "EBADE", "Invalid exchange")
__BIONIC_ERRDEF(53, "EBADR", "Invalid request descriptor")
__BIONIC_ERRDEF(54, "EXFULL", "Exchange full")
__BIONIC_ERRDEF(55, "ENOANO", "No anode")
__BIONIC_ERRDEF(56, "EBADRQC", "Invalid request code")
__BIONIC_ERRDEF(57, "EBADSLT", "Invalid slot")
__BIONIC_ERRDEF(59, "EBFONT", "Bad font file format")
__BIONIC_ERRDEF(60, "ENOSTR", "Device not a stream")
__BIONIC_ERRDEF(61, "ENODATA", "No data available")
__BIONIC_ERRDEF(62, "ETIME", "Timer expired")
__BIONIC_ERRDEF(63, "ENOSR", "Out of streams resources")
__BIONIC_ERRDEF(64, "ENONET", "Machine is not on the network")
__BIONIC_ERRDEF(65, "ENOPKG", "Package not installed")
__BIONIC_ERRDEF(66, "EREMOTE", "Object is remote")
__BIONIC_ERRDEF(67, "ENOLINK", "Link has been severed")
__BIONIC_ERRDEF(68, "EADV", "Advertise error")
__BIONIC_ERRDEF(69, "ESRMNT", "Srmount error")
__BIONIC_ERRDEF(70, "ECOMM", "Communication error on send")
__BIONIC_ERRDEF(71, "EPROTO", "Protocol error")
__BIONIC_ERRDEF(72, "EMULTIHOP", "Multihop attempted")
__BIONIC_ERRDEF(73, "EDOTDOT", "RFS specific error")
__BIONIC_ERRDEF(74, "EBADMSG", "Not a data message")
__BIONIC_ERRDEF(75, "EOVERFLOW", "Value too large for defined data type")
__BIONIC_ERRDEF(76, "ENOTUNIQ", "Name not unique on network")
__BIONIC_ERRDEF(77, "EBADFD", "File descriptor in bad state")
__BIONIC_ERRDEF(78, "EREMCHG", "Remote address changed")
__BIONIC_ERRDEF(79, "ELIBACC", "Can not access a needed shared library")
__BIONIC_ERRDEF(80, "ELIBBAD", "Accessing a corrupted shared library")
__BIONIC_ERRDEF(81, "ELIBSCN", ".lib section in a.out corrupted")
__BIONIC_ERRDEF(82, "ELIBMAX", "Attempting to link in too many shared libraries")
__BIONIC_ERRDEF(83, "ELIBEXEC", "Cannot exec a shared library directly")
__BIONIC_ERRDEF(84, "EILSEQ", "Illegal byte sequence")
__BIONIC_ERRDEF(85, "ERESTART", "Interrupted system call should be restarted")
__BIONIC_ERRDEF(86, "ESTRPIPE", "Streams pipe error")
__BIONIC_ERRDEF(87, "EUSERS", "Too many users")
__BIONIC_ERRDEF(88, "ENOTSOCK", "Socket operation on non-socket")
__BIONIC_ERRDEF(89, "EDESTADDRREQ", "Destination address required")
__BIONIC_ERRDEF(90, "EMSGSIZE", "Message too long")
__BIONIC_ERRDEF(91, "EPROTOTYPE", "Protocol wrong type for socket")
__BIONIC_ERRDEF(92, "ENOPROTOOPT", "Protocol not available")
__BIONIC_ERRDEF(93, "EPROTONOSUPPORT", "Protocol not supported")
__BIONIC_ERRDEF(94, "ESOCKTNOSUPPORT", "Socket type not supported")
__BIONIC_ERRDEF(95, "EOPNOTSUPP", "Operation not supported on transport endpoint")
__BIONIC_ERRDEF(96, "EPFNOSUPPORT", "Protocol family not supported")
__BIONIC_ERRDEF(97, "EAFNOSUPPORT", "Address family not supported by protocol")
__BIONIC_ERRDEF(98, "EADDRINUSE", "Address already in use")
__BIONIC_ERRDEF(99, "EADDRNOTAVAIL", "Cannot assign requested address")
__BIONIC_ERRDEF(100, "ENETDOWN", "Network is down")
__BIONIC_ERRDEF(101, "ENETUNREACH", "Network is unreachable")
__BIONIC_ERRDEF(102, "ENETRESET", "Network dropped connection because of reset")
__BIONIC_ERRDEF(103, "ECONNABORTED", "Software caused connection abort")
__BIONIC_ERRDEF(104, "ECONNRESET", "Connection reset by peer")
__BIONIC_ERRDEF(105, "ENOBUFS", "No buffer space available")
__BIONIC_ERRDEF(106, "EISCONN", "Transport endpoint is already connected")
__BIONIC_ERRDEF(107, "ENOTCONN", "Transport endpoint is not connected")
__BIONIC_ERRDEF(108, "ESHUTDOWN", "Cannot send after transport endpoint shutdown")
__BIONIC_ERRDEF(109, "ETOOMANYREFS", "Too many references: cannot splice")
__BIONIC_ERRDEF(110, "ETIMEDOUT", "Connection timed out")
__BIONIC_ERRDEF(111, "ECONNREFUSED", "Connection refused")
__BIONIC_ERRDEF(112, "EHOSTDOWN", "Host is down")
__BIONIC_ERRDEF(113, "EHOSTUNREACH", "No route to host")
__BIONIC_ERRDEF(114, "EALREADY", "Operation already in progress")
__BIONIC_ERRDEF(115, "EINPROGRESS", "Operation now in progress")
__BIONIC_ERRDEF(116, "ESTALE", "Stale NFS file handle")
__BIONIC_ERRDEF(117, "EUCLEAN", "Structure needs cleaning")
__BIONIC_ERRDEF(118, "ENOTNAM", "Not a XENIX named type file")
__BIONIC_ERRDEF(119, "ENAVAIL", "No XENIX semaphores available")
__BIONIC_ERRDEF(120, "EISNAM", "Is a named type file")
__BIONIC_ERRDEF(121, "EREMOTEIO", "Remote I/O error")
__BIONIC_ERRDEF(122, "EDQUOT", "Quota exceeded")
__BIONIC_ERRDEF(123, "ENOMEDIUM", "No medium found")
__BIONIC_ERRDEF(124, "EMEDIUMTYPE", "Wrong medium type")
__BIONIC_ERRDEF(125, "ECANCELED", "Operation Canceled")
__BIONIC_ERRDEF(126, "ENOKEY", "Required key not available")
__BIONIC_ERRDEF(127, "EKEYEXPIRED", "Key has expired")
__BIONIC_ERRDEF(128, "EKEYREVOKED", "Key has been revoked")
__BIONIC_ERRDEF(129, "EKEYREJECTED", "Key was rejected by service")
__BIONIC_ERRDEF(130, "EOWNERDEAD", "Owner died")
__BIONIC_ERRDEF(131, "ENOTRECOVERABLE", "State not recoverable")
__BIONIC_ERRDEF(132, "ERFKILL", "Operation not possible due to RF-kill")
__BIONIC_ERRDEF(133, "EHWPOISON", "Memory page has hardware error")

#undef __BIONIC_ERRDEF
