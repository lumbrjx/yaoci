#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <sched.h>
#include <string.h>
#include <unistd.h>

#include "yaoci/dp.h"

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
