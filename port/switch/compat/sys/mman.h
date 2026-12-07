/* reSOT (Switch): the part of <sys/mman.h> the runtime's POSIX layer
 * (platform/win32_compat.c, its only user) needs, on libnx.
 *
 * Horizon has no mmap. src/memory_switch.c implements these calls on one
 * virtmem reservation of the guest's 4 GB, backing pages with heap memory
 * mapped through code memory, as street2-nx's runtime does. Anonymous
 * memory files (memfd_create) are heap blocks; a second MAP_SHARED view of
 * one is attempted as a real alias (svcMapProcessCodeMemory) and fails with
 * MAP_FAILED where Horizon refuses it, which the runtime already handles
 * (mirror views are skipped, the tiled aperture reports its state). */
#ifndef RESOT_SWITCH_SYS_MMAN_H
#define RESOT_SWITCH_SYS_MMAN_H

#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PROT_NONE  0x0
#define PROT_READ  0x1
#define PROT_WRITE 0x2
#define PROT_EXEC  0x4

#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20
#define MAP_ANON      MAP_ANONYMOUS
#define MAP_NORESERVE 0x4000
#define MAP_FIXED_NOREPLACE 0x100000
#define MAP_FAILED ((void *)-1)

#define MADV_NORMAL   0
#define MADV_DONTNEED 4

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
int munmap(void *addr, size_t len);
int mprotect(void *addr, size_t len, int prot);
int madvise(void *addr, size_t len, int advice);

/* Anonymous memory files: descriptors of their own, above any newlib one. */
int memfd_create(const char *name, unsigned int flags);
int resot_nx_ftruncate(int fd, off_t size);
int resot_nx_close(int fd);
#define ftruncate(fd, size) resot_nx_ftruncate((fd), (size))
#define close(fd) resot_nx_close(fd)

#ifdef __cplusplus
}
#endif
#endif
