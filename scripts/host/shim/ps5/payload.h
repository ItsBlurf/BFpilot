/* Host-build stand-in for the PS5 SDK payload header (tests only). */
#pragma once
#include <stdlib.h>
static inline void payload_exit(int code) { exit(code); }
