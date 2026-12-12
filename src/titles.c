/*
 * BFpilot - installed titles. See titles.h.
 */
#include "titles.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "extras_util.h"
#include "title_id.h"

const char *const bfpilot_title_bases[BFPILOT_TITLE_BASES] = {"/user", "/mnt/ext0/user", "/mnt/ext1/user"};

static int is_dir(const char *path) {
  struct stat st;
  return !lstat(path, &st) && S_ISDIR(st.st_mode);
}

int bfpilot_title_read_param(const char *path, char *name, size_t name_size, char *version, size_t version_size) {
  char *text = NULL;
  size_t size = 0;
  name[0] = version[0] = 0;
  int rc = ex_read_file(path, 1 << 20, &text, &size);
  if(rc) return rc;
  jl_doc d;
  if(jl_parse(&d, text, size, 20000)) { jl_free(&d); free(text); return -EINVAL; }
  const jl_node *r = jl_root(&d);
  jl_get_string(&d, r, "contentVersion", version, version_size);
  if(!version[0]) jl_get_string(&d, r, "masterVersion", version, version_size);
  const jl_node *loc = jl_get(&d, r, "localizedParameters");
  if(loc) {
    char lang[24] = "";
    jl_get_string(&d, loc, "defaultLanguage", lang, sizeof(lang));
    const jl_node *l = lang[0] ? jl_get(&d, loc, lang) : NULL;
    if(!l) l = jl_get(&d, loc, "en-US");
    if(l) jl_get_string(&d, l, "titleName", name, name_size);
  }
  if(!name[0]) jl_get_string(&d, r, "titleName", name, name_size);
  jl_free(&d);
  free(text);
  return 0;
}

int bfpilot_title_lookup(const char *id, bfpilot_title_info_t *info) {
  memset(info, 0, sizeof(*info));
  if(!bfpilot_title_id_valid(id)) return -EINVAL;
  char path[256];
  for(int i = 0; i < BFPILOT_TITLE_BASES && !info->installed; i++) {
    snprintf(path, sizeof(path), "%s/app/%s", bfpilot_title_bases[i], id);
    if(!is_dir(path)) continue;
    info->installed = 1;
    snprintf(info->base, sizeof(info->base), "%s", bfpilot_title_bases[i]);
    snprintf(path, sizeof(path), "%s/patch/%s", bfpilot_title_bases[i], id);
    info->has_patch = is_dir(path);
  }
  /* appmeta: internal first, then the system copy, then the extended drives. */
  const char *metas[] = {"/user/appmeta", "/system_data/priv/appmeta", "/mnt/ext0/user/appmeta",
                         "/mnt/ext1/user/appmeta"};
  for(size_t i = 0; i < sizeof(metas) / sizeof(metas[0]); i++) {
    snprintf(path, sizeof(path), "%s/%s/param.json", metas[i], id);
    if(bfpilot_title_read_param(path, info->name, sizeof(info->name), info->version, sizeof(info->version)))
      continue;
    snprintf(info->meta_dir, sizeof(info->meta_dir), "%s/%s", metas[i], id);
    break;
  }
  return 0;
}
