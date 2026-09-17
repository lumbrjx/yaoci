#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cgroup.h"
#include "tests.h"
#include "yaoci/dp.h"

/** Create one empty regular file used to model a cgroup control file. */
static void create_control_file(const char *path) {
  int descriptor = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);

  assert(descriptor >= 0);
  assert(close(descriptor) == 0);
}

/** Exercise safe prepare, membership, verification, and removal. */
static void test_filesystem_cgroup_lifecycle(void) {
  char temporary_root[] = "/tmp/yaoci-cgroup.XXXXXX";
  char controllers[PATH_MAX];
  char parent[PATH_MAX];
  char directory[PATH_MAX];
  char processes[PATH_MAX];
  struct dp_cgroup cgroup;
  struct dp_cgroup existing;
  struct stat metadata;

  assert(mkdtemp(temporary_root) != NULL);
  assert(snprintf(controllers, sizeof(controllers), "%s/cgroup.controllers",
                  temporary_root) > 0);
  assert(snprintf(parent, sizeof(parent), "%s/yaoci", temporary_root) > 0);
  assert(snprintf(directory, sizeof(directory), "%s/yaoci/container",
                  temporary_root) > 0);
  assert(snprintf(processes, sizeof(processes), "%s/cgroup.procs",
                  directory) > 0);
  create_control_file(controllers);
  cgroup = dp_cgroup_prepare(temporary_root, "/yaoci/container/");
  assert(cgroup.error == ERROR_NONE);
  assert(cgroup.created);
  assert(stat(directory, &metadata) == 0);
  assert(S_ISDIR(metadata.st_mode));
  assert(dp_cgroup_has_process(cgroup, getpid()) == ERROR_CGROUP_VERIFY);
  create_control_file(processes);
  assert(dp_cgroup_has_process(cgroup, getpid()) == ERROR_CGROUP_MEMBERSHIP);
  assert(dp_cgroup_wait_process(cgroup, getpid(), 20) ==
         ERROR_CGROUP_MEMBERSHIP);
  assert(dp_cgroup_join(cgroup, getpid()) == ERROR_NONE);
  assert(dp_cgroup_wait_process(cgroup, getpid(), 20) == ERROR_NONE);
  dp_cgroup_close(cgroup);
  existing = dp_cgroup_prepare(temporary_root, "yaoci/container");
  assert(existing.error == ERROR_NONE);
  assert(!existing.created);
  dp_cgroup_close(existing);
  assert(unlink(processes) == 0);
  assert(dp_cgroup_remove(temporary_root, "yaoci/container") == ERROR_NONE);
  assert(access(directory, F_OK) == -1 && errno == ENOENT);
  assert(rmdir(parent) == 0);
  assert(unlink(controllers) == 0);
  assert(rmdir(temporary_root) == 0);
}

/** Ensure cgroup paths cannot escape their trusted hierarchy. */
static void test_cgroup_rejects_unsafe_paths(void) {
  char temporary_root[] = "/tmp/yaoci-cgroup-path.XXXXXX";
  char controllers[PATH_MAX];
  struct dp_cgroup cgroup;

  assert(mkdtemp(temporary_root) != NULL);
  assert(snprintf(controllers, sizeof(controllers), "%s/cgroup.controllers",
                  temporary_root) > 0);
  create_control_file(controllers);
  cgroup = dp_cgroup_prepare(temporary_root, "../escape");
  assert(cgroup.error == ERROR_CGROUP_CONFIG);
  cgroup = dp_cgroup_prepare(temporary_root, "/");
  assert(cgroup.error == ERROR_CGROUP_CONFIG);
  assert(unlink(controllers) == 0);
  assert(rmdir(temporary_root) == 0);
}

/** Convert OCI's systemd path into a slice and transient scope name. */
static void test_systemd_scope_identity(void) {
  struct cgroup_handle handle = prepare_cgroup((struct cgroup_settings){
      .path = "system.slice:docker:container123",
      .manager = CGROUP_MANAGER_SYSTEMD});

  assert(handle.error == ERROR_NONE);
  assert(strcmp(handle.slice, "system.slice") == 0);
  assert(strcmp(handle.identity.unit, "docker-container123.scope") == 0);
  assert(handle.identity.path[0] == '\0');
  assert(!handle.identity.owned);

  handle = prepare_cgroup((struct cgroup_settings){
      .path = ":yaoci:container", .manager = CGROUP_MANAGER_SYSTEMD});
  assert(handle.error == ERROR_NONE);
  assert(strcmp(handle.slice, "system.slice") == 0);
  assert(strcmp(handle.identity.unit, "yaoci-container.scope") == 0);

  handle = prepare_cgroup((struct cgroup_settings){
      .path = "system.slice:bad/prefix:container",
      .manager = CGROUP_MANAGER_SYSTEMD});
  assert(handle.error == ERROR_CGROUP_CONFIG);
}

void test_cgroup_suite(void) {
  test_filesystem_cgroup_lifecycle();
  test_cgroup_rejects_unsafe_paths();
  test_systemd_scope_identity();
}
