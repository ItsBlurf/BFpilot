/*
 * BFpilot - title id and add-on label checks shared by the server and worker.
 */
#ifndef BFPILOT_TITLE_ID_H
#define BFPILOT_TITLE_ID_H

#include <string.h>

/* PS5/PS4 title ids: four uppercase letters and five digits (PPSA01234). */
static inline int bfpilot_title_id_valid(const char *id) {
  if(!id || strlen(id) != 9) return 0;
  for(int i = 0; i < 4; i++) if(id[i] < 'A' || id[i] > 'Z') return 0;
  for(int i = 4; i < 9; i++) if(id[i] < '0' || id[i] > '9') return 0;
  return 1;
}

/* Add-on folder labels: 1 to 32 letters or digits. */
static inline int bfpilot_addon_label_valid(const char *label) {
  size_t n = label ? strlen(label) : 0;
  if(!n || n > 32) return 0;
  for(size_t i = 0; i < n; i++) {
    char c = label[i];
    if(!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return 0;
  }
  return 1;
}

#endif
