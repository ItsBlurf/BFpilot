/*
 * BFpilot - running payloads: list, attribution of BFpilot's own launches, stop.
 *
 * Every payload started through the loader is named "payload.elf", so names
 * cannot say what a process is. BFpilot compares the process list before and
 * after each of its own launches and remembers which new process came from
 * which file. Helpers BFpilot starts for itself are protected from Stop.
 */
#pragma once

#include <stddef.h>

#include "websrv.h"

typedef struct bfpilot_launch_mark {
  int *pids;
  int count;
  int valid;
} bfpilot_launch_mark_t;

/* Called around every launch (payload_launch.c). helper=1 marks BFpilot's own
 * helper payloads (PKG worker, archive service, PKG source). */
void bfpilot_proc_launch_begin(bfpilot_launch_mark_t *mark);
void bfpilot_proc_launch_end(bfpilot_launch_mark_t *mark, const char *label, int helper, int sent);

/* GET /api/system/processes, POST /api/system/processes/stop?pid=&confirm= */
int bfpilot_processes_route(const http_request_t *req, int *handled);

/* Label of a pid BFpilot started: 1 and label copied, or 0. */
int bfpilot_proc_attribution(int pid, char *label, size_t label_size, int *helper);
