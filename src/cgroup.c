#include <stdio.h>
#include <string.h>

#include "cgroup.h"

#define CGROUP_ROOT "/sys/fs/cgroup"

/** Copy a cgroup path into its durable normalized representation. */
static enum error_code set_cgroup_path(struct cgroup_identity *identity,
                                       const char *path) {
  size_t length;

  while (*path == '/')
    path++;
  length = strlen(path);
  while (length > 0 && path[length - 1] == '/')
    length--;
  if (length == 0 || length >= sizeof(identity->path))
    return ERROR_CGROUP_CONFIG;
  memcpy(identity->path, path, length);
  identity->path[length] = '\0';
  return ERROR_NONE;
}

struct cgroup_handle prepare_cgroup(struct cgroup_settings settings) {
  struct cgroup_handle handle = {.storage = {.directory = -1}};

  handle.identity.manager = settings.manager;
  if (settings.path == NULL)
    return handle;
  if (settings.manager == CGROUP_MANAGER_SYSTEMD) {
    handle.error = ERROR_CGROUP_UNSUPPORTED;
    return handle;
  }
  handle.error = set_cgroup_path(&handle.identity, settings.path);
  if (handle.error)
    return handle;
  handle.storage = dp_cgroup_prepare(CGROUP_ROOT, handle.identity.path);
  handle.error = handle.storage.error;
  handle.identity.owned = handle.storage.created;
  return handle;
}

enum error_code join_cgroup(struct cgroup_handle *handle, pid_t process) {
  if (handle == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (handle->identity.path[0] == '\0')
    return ERROR_NONE;
  return dp_cgroup_join(handle->storage, process);
}

void close_cgroup(struct cgroup_handle *handle) {
  if (handle == NULL)
    return;
  dp_cgroup_close(handle->storage);
  handle->storage.directory = -1;
}

enum error_code remove_cgroup(struct cgroup_identity cgroup) {
  if (!cgroup.owned || cgroup.path[0] == '\0')
    return ERROR_NONE;
  if (cgroup.manager != CGROUP_MANAGER_FILESYSTEM)
    return ERROR_CGROUP_UNSUPPORTED;
  return dp_cgroup_remove(CGROUP_ROOT, cgroup.path);
}
