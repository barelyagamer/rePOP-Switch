/* reSOT (Switch): Linux's sysinfo(2), for GlobalMemoryStatusEx in
 * platform/win32_compat.c. Answered from svcGetInfo (src/memory_switch.c). */
#ifndef RESOT_SWITCH_SYS_SYSINFO_H
#define RESOT_SWITCH_SYS_SYSINFO_H

#ifdef __cplusplus
extern "C" {
#endif

struct sysinfo {
    long uptime;
    unsigned long loads[3];
    unsigned long totalram, freeram, sharedram, bufferram;
    unsigned long totalswap, freeswap;
    unsigned short procs;
    unsigned long totalhigh, freehigh;
    unsigned int mem_unit;
};

int sysinfo(struct sysinfo *info);

#ifdef __cplusplus
}
#endif
#endif
