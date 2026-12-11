/* Host-build stand-in for the PS5 SDK kernel header (tests only). */
#pragma once
#include <stdint.h>
#include <sys/types.h>
uint32_t kernel_get_fw_version(void);
