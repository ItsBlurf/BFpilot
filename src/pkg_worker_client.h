/*
 * BFpilot - extra PKG worker requests (worker protocol BFPKG/3).
 */
#pragma once

#include <errno.h>
#include <stddef.h>

/* "The console refused" (FreeBSD has no EREMOTEIO; 121 is unused there). */
#ifndef EREMOTEIO
#define EREMOTEIO 121
#endif

/* kind: BFPILOT_UNINSTALL_APP/PATCH/ADDCONT (platform.h). 0 when the console
 * accepted the request; -EREMOTEIO when AppInstUtil refused (*sony_rc set);
 * other negative errno values for worker or validation problems. */
int bfpilot_pkg_worker_uninstall(int kind, const char *title_id, const char *label,
                                 int *sony_rc, char *message, size_t message_size);

/* Close the running game/app. 0 closed, -ENOENT none running, -EREMOTEIO
 * refused (*sony_rc set). */
int bfpilot_pkg_worker_close_app(int *sony_rc, char *message, size_t message_size);
