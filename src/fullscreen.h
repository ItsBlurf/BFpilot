/*
 * BFpilot - BFpilot over the whole TV. Routes under /api/settings/fullscreen.
 *
 * The console's browser is a card of the system menu (SceShellUI), opened by
 * the menu's own link "pscontrolcenter:main?target=action-card&type=
 * ActionCardWebBrowser". The link can hide the browser's bar but not choose a
 * larger card: the menu's script asks for 1540x810 and limits every card to
 * 1752x810. Five small numbers in the loaded script decide that. BFpilot finds
 * them by the shape of the code around them, never by fixed addresses:
 *
 *   card width, height  changed only while the link opens, then put back
 *   largest card        stays raised until the menu restarts; the menu's own
 *                       cards are smaller, so they do not change
 *   square button       keeps a card that was opened large from shrinking
 *
 * The opened page is /?fullscreen=1&view=settings#/folder. It posts to
 * .../fullscreen/ready once it runs, which is when the sizes go back.
 *
 * Changing the numbers pauses the menu for a few milliseconds, twice per opening.
 * Nothing on disk changes. A console whose menu does not match is left alone.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "websrv.h"

#ifdef __cplusplus
extern "C" {
#endif

int bfpilot_fullscreen_route(const http_request_t *req, int *handled);

/* Opens BFpilot's page on the TV, over the whole screen or as the normal
 * browser card. view is the section, path the folder in Files; both may be
 * empty. Returns 0, -ENOTSUP when the menu does not match, or another negative
 * errno. Waits until the new page runs. */
int bfpilot_fullscreen_open(int full, unsigned short port, const char *view, const char *path);

#ifdef __cplusplus
}
#endif
