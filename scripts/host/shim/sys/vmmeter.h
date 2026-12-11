/* Host-build stand-in for FreeBSD's vmmeter (tests only). */
#pragma once
#include <stdint.h>
struct vmtotal { int64_t t_free; int64_t t_rm; int64_t t_vm; int64_t pad[13]; };
