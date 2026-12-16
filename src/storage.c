/*
 * BFpilot - Storage section. See storage.h. Written for BFpilot (MIT).
 *
 * Uninstall always goes through the console's installer (AppInstUtil in the
 * PKG worker); BFpilot never deletes game folders itself.
 */
#include "storage.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "diag.h"
#include "extras_util.h"
#include "fs_errors.h"
#include "platform.h"
#include "search.h"
#include "title_id.h"
#include "titles.h"

#define TITLES_MAX 2000
#define ENTRIES_MAX 20000 /* folder entries looked at, accepted or not */

/* Missing bases are normal when no external drive is present. */
static int title_folder(const char *path, const dev_t *device, struct stat *st, int *failed) {
  if(lstat(path, st)) {
    if(bfpilot_fs_fatal(errno)) *failed = errno;
    return 0;
  }
  return S_ISDIR(st->st_mode) && (!device || st->st_dev == *device);
}

static struct dirent *next_title(DIR *dir, int *failed) {
  errno = 0;
  struct dirent *entry = readdir(dir);
  if(!entry && errno) *failed = errno;
  return entry;
}

static void title_json(jw_buf *b, int *first, const char *kind, const char *id, const char *label,
                       const char *base, const bfpilot_title_info_t *info, const char *folder) {
  jw_raw(b, *first ? "{" : ",{");
  *first = 0;
  int f = 1;
  jw_key(b, &f, "kind"); jw_str(b, kind);
  jw_key(b, &f, "id"); jw_str(b, id);
  jw_key(b, &f, "label"); jw_str(b, label ? label : "");
  jw_key(b, &f, "base"); jw_str(b, base);
  jw_key(b, &f, "folder"); jw_str(b, folder);
  jw_key(b, &f, "name"); jw_str(b, info->name[0] ? info->name : id);
  jw_key(b, &f, "version"); jw_str(b, info->version);
  jw_key(b, &f, "icon"); jw_raw(b, info->icon[0] ? "true" : "false");
  jw_raw(b, "}");
}

static int titles_request(const http_request_t *req) {
  jw_buf b = {0};
  jw_raw(&b, "{\"ok\":true,\"titles\":[");
  int first = 1, count = 0, seen = 0, failed = 0;
  char path[512];
  for(int i = 0; i < BFPILOT_TITLE_BASES && !failed; i++) {
    const char *base = bfpilot_title_bases[i];
    static const char *const kinds[] = {"app", "patch", "addcont"};
    for(int k = 0; k < 3 && !failed; k++) {
      snprintf(path, sizeof(path), "%s/%s", base, kinds[k]);
      struct stat root, st;
      if(!title_folder(path, NULL, &root, &failed)) continue;
      DIR *dir = bfpilot_open_dir(path, &root.st_dev);
      if(!dir) { if(bfpilot_fs_fatal(errno)) failed = errno; continue; }
      struct dirent *e;
      while(!failed && count < TITLES_MAX && seen < ENTRIES_MAX && (e = next_title(dir, &failed))) {
        seen++;
        if(!bfpilot_title_id_valid(e->d_name)) continue;
        char folder[512];
        snprintf(folder, sizeof(folder), "%s/%s", path, e->d_name);
        if(!title_folder(folder, &root.st_dev, &st, &failed)) continue;
        bfpilot_title_info_t info;
        int rc = bfpilot_title_lookup(e->d_name, &info);
        if(rc) { failed = -rc; break; }
        if(k < 2) {
          title_json(&b, &first, kinds[k], e->d_name, NULL, base, &info, folder);
          count++;
          continue;
        }
        DIR *sub = bfpilot_open_dir(folder, &root.st_dev);
        if(!sub) { if(bfpilot_fs_fatal(errno)) failed = errno; continue; }
        struct dirent *a;
        while(!failed && count < TITLES_MAX && seen < ENTRIES_MAX && (a = next_title(sub, &failed))) {
          seen++;
          if(!bfpilot_addon_label_valid(a->d_name)) continue;
          char addon[600];
          snprintf(addon, sizeof(addon), "%s/%s", folder, a->d_name);
          if(!title_folder(addon, &root.st_dev, &st, &failed)) continue;
          title_json(&b, &first, "addcont", e->d_name, a->d_name, base, &info, addon);
          count++;
        }
        if(closedir(sub) && !failed) failed = errno;
      }
      if(closedir(dir) && !failed) failed = errno;
    }
  }
  if(failed) {
    jw_free(&b);
    return ex_send_error(req, 500, "Could not read installed titles. Check the drive.");
  }
  jw_fmt(&b, "],\"truncated\":%s}", count >= TITLES_MAX || seen >= ENTRIES_MAX ? "true" : "false");
  return ex_send_json(req, 200, &b);
}

static int icon_request(const http_request_t *req) {
  char id[16];
  if(!ex_arg(req, "id", id, sizeof(id)) || !bfpilot_title_id_valid(id)) return ex_send_error(req, 400, "Invalid title");
  bfpilot_title_info_t info;
  if(bfpilot_title_lookup(id, &info)) return ex_send_error(req, 500, "Could not read title");
  if(!info.icon[0]) return ex_send_error(req, 404, "No icon");
  char *data = NULL;
  size_t size = 0;
  if(ex_read_file(info.icon, 4 << 20, &data, &size)) return ex_send_error(req, 404, "No icon");
  int rc = websrv_send(req->fd, 200, "image/png", data, size);
  free(data);
  return rc;
}

static int parse_target(const http_request_t *req, int *kind, char *id, char *label, char *folder, size_t folder_size,
                        const char **error) {
  char k[16];
  ex_arg(req, "kind", k, sizeof(k));
  ex_arg(req, "id", id, 16);
  ex_arg(req, "label", label, 40);
  *error = "Invalid title";
  if(!bfpilot_title_id_valid(id)) return 400;
  if(!strcmp(k, "app")) *kind = BFPILOT_UNINSTALL_APP;
  else if(!strcmp(k, "patch")) *kind = BFPILOT_UNINSTALL_PATCH;
  else if(!strcmp(k, "addcont")) {
    *kind = BFPILOT_UNINSTALL_ADDCONT;
    if(!bfpilot_addon_label_valid(label)) { *error = "Invalid add-on"; return 400; }
  } else return 400;
  /* An unreadable location cannot establish that the title is gone. */
  folder[0] = 0;
  int lookup_error = 0;
  for(int i = 0; i < BFPILOT_TITLE_BASES && !folder[0]; i++) {
    char path[256];
    if(*kind == BFPILOT_UNINSTALL_ADDCONT) snprintf(path, sizeof(path), "%s/addcont/%s/%s", bfpilot_title_bases[i], id, label);
    else snprintf(path, sizeof(path), "%s/%s/%s", bfpilot_title_bases[i], k, id);
    struct stat st;
    if(lstat(path, &st) == 0) {
      if(S_ISDIR(st.st_mode)) snprintf(folder, folder_size, "%s", path);
      else lookup_error = EINVAL;
    } else if(errno != ENOENT) {
      lookup_error = errno;
      bfpilot_log("storage: unable to verify title %s on base %d: errno=%d", id, i, lookup_error);
      if(bfpilot_fs_fatal(lookup_error)) break;
    }
  }
  if(!folder[0] && lookup_error) {
    *error = "Could not verify whether the title is installed. Check Storage before retrying.";
    return 503;
  }
  return 0;
}

static int exists_request(const http_request_t *req) {
  int kind;
  char id[16], label[40], folder[256];
  const char *error;
  int status = parse_target(req, &kind, id, label, folder, sizeof(folder), &error);
  if(status) return ex_send_error(req, status, error);
  jw_buf b = {0};
  jw_fmt(&b, "{\"ok\":true,\"exists\":%s}", folder[0] ? "true" : "false");
  return ex_send_json(req, 200, &b);
}

static int uninstall_request(const http_request_t *req) {
  if(!ex_action_ok(req)) return ex_send_error(req, 403, "Uninstall needs a confirmed request");
  int kind;
  char id[16], label[40], folder[256];
  const char *error;
  int status = parse_target(req, &kind, id, label, folder, sizeof(folder), &error);
  if(status) return ex_send_error(req, status, error);
  if(!folder[0]) return ex_send_error(req, 404, "It is not installed");
  int sony_rc = 0;
  char message[256] = "";
  bfpilot_log("storage: uninstall kind=%d id=%s label=%s", kind, id, label);
  int rc = bfpilot_platform_uninstall(kind, id, kind == BFPILOT_UNINSTALL_ADDCONT ? label : NULL, &sony_rc,
                                      message, sizeof(message));
  bfpilot_log("storage: uninstall rc=%d sony=0x%08X", rc, (unsigned)sony_rc);
  jw_buf b = {0};
  jw_fmt(&b, "{\"ok\":%s,\"sony_rc\":%u,\"message\":", rc ? "false" : "true", (unsigned)sony_rc);
  jw_str(&b, message[0] ? message : rc ? "The console could not start the uninstall. Nothing was deleted." : "Removing");
  jw_raw(&b, ",\"error\":");
  jw_str(&b, rc ? (message[0] ? message : "Uninstall failed. Nothing was deleted.") : "");
  jw_raw(&b, "}");
  return ex_send_json(req, rc ? (rc == -EREMOTEIO ? 409 : 502) : 200, &b);
}

int bfpilot_storage_route(const http_request_t *req, int *handled) {
  *handled = 1;
  const char *p = req->path;
  if(!strcmp(p, "/api/storage/titles")) return titles_request(req);
  if(!strcmp(p, "/api/storage/icon")) return icon_request(req);
  if(!strcmp(p, "/api/storage/exists")) return exists_request(req);
  if(ex_is_post(req) && !strcmp(p, "/api/storage/uninstall")) return uninstall_request(req);
  if(!strcmp(p, "/api/storage/largest")) return bfpilot_search_largest_request(req);
  *handled = 0;
  return 0;
}
