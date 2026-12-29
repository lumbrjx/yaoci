#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <linux/nsfs.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <grp.h>
#include <sys/ioctl.h>
#include <sys/statfs.h>
#include <sys/wait.h>
#include <unistd.h>

#include "yaoci/dp.h"
#include "yaoci/process.h"

/** Convert project namespace policy into unshare flags. */
static int unshare_flags(unsigned namespaces) {
  int flags = 0;

  if (namespaces & DP_NAMESPACE_MOUNT)
    flags |= CLONE_NEWNS;
  if (namespaces & DP_NAMESPACE_UTS)
    flags |= CLONE_NEWUTS;
  if (namespaces & DP_NAMESPACE_IPC)
    flags |= CLONE_NEWIPC;
  if (namespaces & DP_NAMESPACE_NETWORK)
    flags |= CLONE_NEWNET;
  if (namespaces & DP_NAMESPACE_CGROUP)
    flags |= CLONE_NEWCGROUP;
  if (namespaces & DP_NAMESPACE_TIME)
    flags |= CLONE_NEWTIME;
  return flags;
}

int dp_namespace_clone_flags(unsigned namespaces) {
  int flags = 0;

  /* A PID namespace made with the user namespace is owned by it (proc mounts). */
  if (namespaces & DP_NAMESPACE_PID)
    flags |= CLONE_NEWPID;
  if (namespaces & DP_NAMESPACE_USER)
    flags |= CLONE_NEWUSER;
  return flags;
}

enum error_code dp_enter_namespaces(unsigned namespaces) {
  int flags;

  /* The user namespace was already created by clone(). */
  flags = unshare_flags(namespaces);
  if (flags == 0)
    return ERROR_NONE;
  if (unshare(flags) == -1)
    return dp_record_failure(ERROR_NAMESPACE_CREATE, "unshare", NULL);
  return ERROR_NONE;
}

enum error_code dp_set_hostname(const char *hostname) {
  if (hostname == NULL || hostname[0] == '\0')
    return ERROR_NONE;
  if (sethostname(hostname, strlen(hostname)) == -1)
    return dp_record_failure(ERROR_HOSTNAME_SET, "sethostname", hostname);
  return ERROR_NONE;
}

/** Return the clone flag for a namespace that can be joined, else zero. */
static int join_flag(unsigned kind) {
  switch (kind) {
  case DP_NAMESPACE_NETWORK:
    return CLONE_NEWNET;
  case DP_NAMESPACE_IPC:
    return CLONE_NEWIPC;
  case DP_NAMESPACE_UTS:
    return CLONE_NEWUTS;
  case DP_NAMESPACE_CGROUP:
    return CLONE_NEWCGROUP;
  case DP_NAMESPACE_PID:
    return CLONE_NEWPID;
  case DP_NAMESPACE_USER:
    return CLONE_NEWUSER;
  default:
    return 0;
  }
}

/**
 * Open a namespace file and verify the descriptor itself, not the path: it
 * must live on nsfs and be exactly the expected kind of namespace.
 */
static int open_namespace(const char *path, int flag) {
  struct statfs filesystem;
  int descriptor;

  if (path == NULL || path[0] != '/') {
    errno = EINVAL;
    return -1;
  }
  descriptor = open(path, O_RDONLY | O_CLOEXEC);
  if (descriptor == -1)
    return -1;
  if (fstatfs(descriptor, &filesystem) == -1 ||
      (unsigned long)filesystem.f_type != (unsigned long)NSFS_MAGIC ||
      ioctl(descriptor, NS_GET_NSTYPE) != flag) {
    /* Not a namespace file of the right kind: report that, not a stale errno. */
    close(descriptor);
    errno = EINVAL;
    return -1;
  }
  return descriptor;
}

/**
 * Check linux.namespaces entries that carry a path (joins).
 *
 * Accepts no joins. Otherwise rejects when:
 *   - there are more than PROCESS_NAMESPACE_JOIN_MAX (8)
 *   - the kind cannot be joined: only network, IPC, UTS, cgroup, PID and
 *     user can (join_flag); mount and time are refused
 *   - the same kind is joined twice, or is also being created
 *   - a user namespace is being created (joined namespaces would belong
 *     to a different user namespace)
 *   - the path is not absolute, does not open, is not on nsfs, or is a
 *     namespace of another kind (open_namespace checks the descriptor)
 */
enum error_code dp_validate_namespace_joins(const struct namespace_join *joins,
                                            size_t count, unsigned created) {
  unsigned seen = 0;
  size_t index;

  if (count == 0)
    return ERROR_NONE;
  if (joins == NULL || count > PROCESS_NAMESPACE_JOIN_MAX)
    return ERROR_NAMESPACE_CONFIG;
  for (index = 0; index < count; index++) {
    int flag = join_flag(joins[index].kind);
    int descriptor;

    /* Joined namespaces would be owned outside a user namespace we create. */
    if (flag == 0 || (seen & joins[index].kind) ||
        (created & joins[index].kind) || (created & DP_NAMESPACE_USER))
      return ERROR_NAMESPACE_CONFIG;
    seen |= joins[index].kind;
    descriptor = open_namespace(joins[index].path, flag);
    if (descriptor == -1)
      return ERROR_NAMESPACE_CONFIG;
    if (close(descriptor) == -1)
      return ERROR_NAMESPACE_CONFIG;
  }
  return ERROR_NONE;
}

enum error_code dp_join_namespaces(const struct namespace_join *joins,
                                   size_t count) {
  size_t index;
  int pass;

  /* The user namespace goes first: it grants the rights to join the rest. */
  for (pass = 0; pass < 2; pass++) {
    for (index = 0; index < count; index++) {
      bool is_user = joins[index].kind == DP_NAMESPACE_USER;
      int flag = join_flag(joins[index].kind);
      int descriptor;
      int joined;
      int closed;
      int saved;

      if (flag == 0)
        return ERROR_NAMESPACE_CONFIG;
      if (joins[index].kind == DP_NAMESPACE_PID || is_user != (pass == 0))
        continue;
      descriptor = open_namespace(joins[index].path, flag);
      if (descriptor == -1)
        return dp_record_failure(ERROR_NAMESPACE_JOIN, "open",
                                 joins[index].path);
      joined = setns(descriptor, flag);
      saved = errno;
      closed = close(descriptor);
      if (joined == -1) {
        errno = saved;
        return dp_record_failure(ERROR_NAMESPACE_JOIN, "setns",
                                 joins[index].path);
      }
      if (closed == -1)
        return dp_record_failure(ERROR_NAMESPACE_JOIN, "close",
                                 joins[index].path);
      /* Act as the namespace's root so later setup has a mapped identity. */
      if (is_user && dp_become_namespace_root()) {
        /* Its own note is for another code; keep its errno on this one. */
        return dp_record_failure(ERROR_NAMESPACE_JOIN, "become root",
                                 joins[index].path);
      }
    }
  }
  return ERROR_NONE;
}

/** Return the PID namespace path to join, or NULL when none is requested. */
static const char *pid_join_path(const struct namespace_join *joins,
                                 size_t count) {
  size_t index;

  for (index = 0; index < count; index++) {
    if (joins[index].kind == DP_NAMESPACE_PID)
      return joins[index].path;
  }
  return NULL;
}

struct dp_pid_result dp_fork_joined(const struct namespace_join *joins,
                                    size_t count) {
  const char *path = pid_join_path(joins, count);
  struct dp_pid_result result;
  int saved;
  int target;
  bool restored;

  if (path == NULL)
    return dp_fork();
  /* setns(CLONE_NEWPID) only changes where later children are born. */
  saved = open("/proc/self/ns/pid_for_children", O_RDONLY | O_CLOEXEC);
  target = open_namespace(path, CLONE_NEWPID);
  if (saved == -1 || target == -1 || setns(target, CLONE_NEWPID) == -1) {
    if (saved != -1)
      close(saved);
    if (target != -1)
      close(target);
    return (struct dp_pid_result){-1, ERROR_NAMESPACE_JOIN};
  }
  result = dp_fork();
  if (result.pid == 0) {
    close(saved);
    close(target);
    return result;
  }
  restored = setns(saved, CLONE_NEWPID) == 0;
  close(saved);
  close(target);
  if (!restored && result.pid > 0) {
    int status;

    kill(result.pid, SIGKILL);
    waitpid(result.pid, &status, 0);
    return (struct dp_pid_result){-1, ERROR_NAMESPACE_JOIN};
  }
  return result;
}

/** Format and write one id-map file in a single write, as the kernel requires. */
static enum error_code write_id_map(pid_t child, const char *file,
                                    const struct id_mapping *maps,
                                    size_t count) {
  char path[64];
  char text[512];
  size_t used = 0;
  struct dp_fd_io written;
  size_t index;
  int descriptor;
  enum error_code error;

  for (index = 0; index < count; index++) {
    int length = snprintf(text + used, sizeof(text) - used, "%u %u %u\n",
                          maps[index].container, maps[index].host,
                          maps[index].size);

    if (length < 0 || (size_t)length >= sizeof(text) - used)
      return ERROR_NAMESPACE_CONFIG;
    used += (size_t)length;
  }
  if (snprintf(path, sizeof(path), "/proc/%ld/%s", (long)child, file) < 0)
    return ERROR_NAMESPACE_CREATE;
  descriptor = open(path, O_WRONLY | O_CLOEXEC);
  if (descriptor == -1)
    return dp_record_failure(ERROR_NAMESPACE_CREATE, "open", path);
  /* A short write sets no errno; clear it so the note does not blame an old one. */
  errno = 0;
  written = dp_write(descriptor, text, used);
  error = written.error || written.size != used
              ? dp_record_failure(ERROR_NAMESPACE_CREATE, "write", path)
              : ERROR_NONE;
  if (close(descriptor) == -1 && !error)
    error = dp_record_failure(ERROR_NAMESPACE_CREATE, "close", path);
  return error;
}

enum error_code dp_write_id_maps(pid_t child, const struct id_mapping *uids,
                                 size_t uid_count,
                                 const struct id_mapping *gids,
                                 size_t gid_count) {
  bool deny_setgroups = geteuid() != 0;
  enum error_code error;

  if (child <= 0 || uids == NULL || gids == NULL || uid_count == 0 ||
      gid_count == 0 || uid_count > PROCESS_ID_MAP_MAX ||
      gid_count > PROCESS_ID_MAP_MAX)
    return ERROR_INVALID_ARGUMENT;
  error = write_id_map(child, "uid_map", uids, uid_count);
  if (!error && deny_setgroups) {
    char path[64];
    int descriptor;
    struct dp_fd_io written;

    if (snprintf(path, sizeof(path), "/proc/%ld/setgroups", (long)child) < 0)
      return ERROR_NAMESPACE_CREATE;
    descriptor = open(path, O_WRONLY | O_CLOEXEC);
    if (descriptor == -1)
      return dp_record_failure(ERROR_NAMESPACE_CREATE, "open", path);
    errno = 0;
    written = dp_write(descriptor, "deny", 4);
    error = written.error || written.size != 4
                ? dp_record_failure(ERROR_NAMESPACE_CREATE, "write", path)
                : ERROR_NONE;
    if (close(descriptor) == -1 && !error)
      error = dp_record_failure(ERROR_NAMESPACE_CREATE, "close", path);
  }
  return error ? error : write_id_map(child, "gid_map", gids, gid_count);
}

enum error_code dp_become_namespace_root(void) {
  /* Dropping groups is refused once setgroups was denied; that is fine. */
  if (setresgid(0, 0, 0) == -1)
    return dp_record_failure(ERROR_PROCESS_GID, "setresgid", NULL);
  if (setgroups(0, NULL) == -1 && errno != EPERM)
    return dp_record_failure(ERROR_PROCESS_GROUPS, "setgroups", NULL);
  if (setresuid(0, 0, 0) == -1)
    return dp_record_failure(ERROR_PROCESS_UID, "setresuid", NULL);
  return ERROR_NONE;
}

bool dp_unprivileged(void) {
  return geteuid() != 0;
}
