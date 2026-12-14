/*
 * BFpilot - Settings: fan target and temperatures. Routes under /api/settings/.
 *
 * Settings /data/BFpilot/fan.json        {"enabled","target","apply_at_start"}
 * Stock    /data/BFpilot/fan-state.json  {"boot_sec","stock"}: the first target
 *          read on each console boot, before BFpilot writes anything.
 */
#pragma once

#include "websrv.h"

#define BFPILOT_FAN_MIN_C 50
#define BFPILOT_FAN_MAX_C 91
#define BFPILOT_FAN_GUARD_MS 2000
#define BFPILOT_FAN_CONFLICT_POLLS 3
#define BFPILOT_FAN_FAILURE_POLLS 3

int bfpilot_settings_route(const http_request_t *req, int *handled);
/* Records stock and, when enabled with apply-at-start, starts the guard. */
void bfpilot_settings_start(void);
/* Stops the guard and puts the console's own target back when the current one
 * is BFpilot's. 0, or negative errno when the fan keeps BFpilot's target. */
int bfpilot_settings_fan_release(void);
