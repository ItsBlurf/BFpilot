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
#include "fs_errors.h"
#include "pkg_file.h"
#include "title_id.h"

const char *const bfpilot_title_bases[BFPILOT_TITLE_BASES] = {"/user", "/mnt/ext0/user", "/mnt/ext1/user"};

static int is_dir(const char *path) {
  struct stat st;
  if(lstat(path, &st)) return bfpilot_fs_fatal(errno) ? -errno : 0;
  return S_ISDIR(st.st_mode);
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
    int found = is_dir(path);
    if(found < 0) return found;
    if(!found) continue;
    info->installed = 1;
    snprintf(info->base, sizeof(info->base), "%s", bfpilot_title_bases[i]);
    snprintf(path, sizeof(path), "%s/patch/%s", bfpilot_title_bases[i], id);
    found = is_dir(path);
    if(found < 0) return found;
    info->has_patch = found;
  }
  /* appmeta: internal first, then the system copy, then the extended drives. */
  const char *metas[] = {"/user/appmeta", "/system_data/priv/appmeta", "/mnt/ext0/user/appmeta",
                         "/mnt/ext1/user/appmeta"};
  for(size_t i = 0; i < sizeof(metas) / sizeof(metas[0]); i++) {
    snprintf(path, sizeof(path), "%s/%s/param.json", metas[i], id);
    int rc = bfpilot_title_read_param(path, info->name, sizeof(info->name), info->version, sizeof(info->version));
    if(bfpilot_fs_fatal(-rc)) return rc;
    if(rc) continue;
    snprintf(info->meta_dir, sizeof(info->meta_dir), "%s/%s", metas[i], id);
    break;
  }
  /* Homebrew tiles keep their metadata in the app folder itself. */
  if(!info->meta_dir[0] && info->installed) {
    snprintf(path, sizeof(path), "%s/app/%s/sce_sys/param.json", info->base, id);
    int rc = bfpilot_title_read_param(path, info->name, sizeof(info->name), info->version, sizeof(info->version));
    if(bfpilot_fs_fatal(-rc)) return rc;
    if(!rc)
      snprintf(info->meta_dir, sizeof(info->meta_dir), "%s/app/%s/sce_sys", info->base, id);
  }
  /* PS4 titles: param.sfo in the system appmeta copy. */
  for(size_t i = 0; !info->meta_dir[0] && i < sizeof(metas) / sizeof(metas[0]); i++) {
    snprintf(path, sizeof(path), "%s/%s/param.sfo", metas[i], id);
    int rc = bfpilot_sfo_read_file(path, info->name, sizeof(info->name), info->version, sizeof(info->version));
    if(bfpilot_fs_fatal(-rc)) return rc;
    if(rc) continue;
    snprintf(info->meta_dir, sizeof(info->meta_dir), "%s/%s", metas[i], id);
  }
  /* The icon can sit beside the metadata, in /user/appmeta, or in the app folder. */
  char candidates[3][160];
  int nc = 0;
  if(info->meta_dir[0]) snprintf(candidates[nc++], sizeof(candidates[0]), "%s/icon0.png", info->meta_dir);
  snprintf(candidates[nc++], sizeof(candidates[0]), "/user/appmeta/%s/icon0.png", id);
  if(info->installed) snprintf(candidates[nc++], sizeof(candidates[0]), "%s/app/%s/sce_sys/icon0.png", info->base, id);
  for(int i = 0; i < nc; i++) {
    struct stat st;
    if(lstat(candidates[i], &st)) {
      if(bfpilot_fs_fatal(errno)) return -errno;
      continue;
    }
    if(S_ISREG(st.st_mode)) {
      snprintf(info->icon, sizeof(info->icon), "%s", candidates[i]);
      break;
    }
  }
  return 0;
}
