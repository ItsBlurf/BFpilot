/*
 * BFpilot - the user's own settings, finish notices, console facts and cache.
 * Routes under /api/settings/: prefs, console, cache/clear.
 *
 * Settings /data/BFpilot/settings.json
 *   {"notify_jobs":bool,"fullscreen":bool,"text_size":"normal"}
 * text_size is the console browser's choice; other devices keep their own.
 * fullscreen: the page the home screen opens moves to fullscreen by itself.
 */
#pragma once

#include <stddef.h>

#include "websrv.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Jobs shorter than this end without a PS5 notification. */
#ifndef BFPILOT_NOTIFY_JOB_MS
#define BFPILOT_NOTIFY_JOB_MS 15000
#elif defined(BFPILOT_HOST_BUILD)
long bfpilot_fake_notify_ms(void); /* tests set their own limit */
#endif

int bfpilot_app_settings_route(const http_request_t *req, int *handled);

/* A PS5 notification for a finished job, when the user wants them and the job
 * ran long enough. detail may be empty. */
void bfpilot_notify_job(const char *title, const char *detail, long elapsed_ms);

/* The console's network address, or "" without a network. */
void bfpilot_lan_ip(char *out, size_t size);

#ifdef __cplusplus
}
#endif
