/*
 * BFpilot - the user's own settings, finish notices, console facts and cache.
 * Routes under /api/settings/: prefs, console, cache/clear.
 *
 * Settings /data/BFpilot/settings.json
 *   {"notify_jobs":bool,"fullscreen":bool,"text_size":"normal","copy_mode":"both",
 *    "packages":bool,"payloads":bool,"storage":bool,"fan":bool}
 * text_size is the console browser's choice; other devices keep their own.
 * copy_mode: which copy and move buttons Files shows: "paste" (Copy & paste),
 * "folder" (Send to folder) or "both".
 * fullscreen: the page the home screen opens moves to fullscreen by itself.
 */
#pragma once

#include <stddef.h>

#include "websrv.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Features the user can turn off. A missing setting means on. */
enum { BFPILOT_PACKAGES, BFPILOT_PAYLOADS, BFPILOT_STORAGE, BFPILOT_FAN, BFPILOT_FEATURES };
extern const char *const bfpilot_feature_names[BFPILOT_FEATURES];
void bfpilot_settings_features(int on[BFPILOT_FEATURES]);
int bfpilot_settings_save_feature(int feature, int on);
void bfpilot_settings_copy_mode(char *out, size_t size);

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
