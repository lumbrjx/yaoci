#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <fcntl.h>
#include <linux/magic.h>
#include <linux/nsfs.h>
#include <sched.h>
#include <signal.h>
#include <string.h>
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
  return namespaces & DP_NAMESPACE_PID ? CLONE_NEWPID : 0;
}

enum error_code dp_enter_namespaces(unsigned namespaces) {
  int flags;

  if (namespaces & DP_NAMESPACE_USER)
    return ERROR_NAMESPACE_UNSUPPORTED;
  flags = unshare_flags(namespaces);
  if (flags == 0)
    return ERROR_NONE;
  return unshare(flags) == 0 ? ERROR_NONE : ERROR_NAMESPACE_CREATE;
}

enum error_code dp_set_hostname(const char *hostname) {
  if (hostname == NULL || hostname[0] == '\0')
    return ERROR_NONE;
  return sethostname(hostname, strlen(hostname)) == 0 ? ERROR_NONE
                                                    : ERROR_HOSTNAME_SET;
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

  if (path == NULL || path[0] != '/')
    return -1;
  descriptor = open(path, O_RDONLY | O_CLOEXEC);
  if (descriptor == -1)
    return -1;
  if (fstatfs(descriptor, &filesystem) == -1 ||
      (unsigned long)filesystem.f_type != (unsigned long)NSFS_MAGIC ||
      ioctl(descriptor, NS_GET_NSTYPE) != flag) {
    close(descriptor);
    return -1;
  }
  return descriptor;
}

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

    if (flag == 0 || (seen & joins[index].kind) ||
        (created & joins[index].kind))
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

  for (index = 0; index < count; index++) {
    int flag = join_flag(joins[index].kind);
    int descriptor;
    int joined;

    if (flag == 0)
      return ERROR_NAMESPACE_CONFIG;
    if (joins[index].kind == DP_NAMESPACE_PID)
      continue;
    descriptor = open_namespace(joins[index].path, flag);
    if (descriptor == -1)
      return ERROR_NAMESPACE_JOIN;
    joined = setns(descriptor, flag);
    if (close(descriptor) == -1 || joined == -1)
      return ERROR_NAMESPACE_JOIN;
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
