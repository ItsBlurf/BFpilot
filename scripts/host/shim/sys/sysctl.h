/* Host-build stand-in: glibc has no sysctl. The fake platform implements these. */
#pragma once
#include <stddef.h>
#define CTL_KERN 1
#define CTL_HW 6
#define CTL_VM 2
#define HW_PHYSMEM 5
#define VM_TOTAL 1
#define KERN_PROC 14
#define KERN_PROC_PROC 8
#define KERN_BOOTTIME 21
int sysctl(const int *name, unsigned int namelen, void *oldp, size_t *oldlenp,
           const void *newp, size_t newlen);
int sysctlbyname(const char *name, void *oldp, size_t *oldlenp,
                 const void *newp, size_t newlen);
