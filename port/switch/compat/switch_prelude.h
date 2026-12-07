/* reSOT (Switch): included before every C source of the runtime, the host
 * and the lifted code (CMakeLists.txt). What newlib on libnx lacks that the
 * POSIX paths of the shared sources take for granted, declared here and
 * implemented in src/newlib_switch.c. Keep it small: the lifted translation
 * units include it too. */
#ifndef RESOT_SWITCH_PRELUDE_H
#define RESOT_SWITCH_PRELUDE_H

#ifndef __SWITCH__
#error "port/switch is built with devkitPro's Switch toolchain"
#endif

#include <sys/types.h>

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif
/* One log stream for every thread. newlib on libnx gives each thread its own
 * reent, and with it a stderr FILE of its own on the same descriptor: their
 * writes raced on the file offset, overwrote each other and left stale
 * sectors in the log. resot_log (main_switch.c) is one FILE, whose lock
 * serialises every fprintf. Until main opens it, it is the C library's. */
extern FILE *resot_log;
#undef stderr
#define stderr (resot_log ? resot_log : _REENT->_stderr)
ssize_t pread(int fd, void *buf, size_t count, off_t offset);
ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset);
#ifdef __cplusplus
}
#endif

#endif
