#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <sched.h>

#include "namespace_manager.h"

/** Convert the project namespace policy into kernel namespace flags. */
static int namespace_flags(unsigned namespaces) {
  int flags = 0;

  if (namespaces & PROCESS_NAMESPACE_MOUNT)
    flags |= CLONE_NEWNS;
  if (namespaces & PROCESS_NAMESPACE_UTS)
    flags |= CLONE_NEWUTS;
  if (namespaces & PROCESS_NAMESPACE_IPC)
    flags |= CLONE_NEWIPC;
  if (namespaces & PROCESS_NAMESPACE_NETWORK)
    flags |= CLONE_NEWNET;
  if (namespaces & PROCESS_NAMESPACE_CGROUP)
    flags |= CLONE_NEWCGROUP;
  if (namespaces & PROCESS_NAMESPACE_TIME)
    flags |= CLONE_NEWTIME;
  return flags;
}

int namespace_clone_flags(unsigned namespaces) {
  return namespaces & PROCESS_NAMESPACE_PID ? CLONE_NEWPID : 0;
}

enum error_code enter_namespaces(unsigned namespaces) {
  int flags;

  if (namespaces & PROCESS_NAMESPACE_USER)
    return ERROR_NAMESPACE_UNSUPPORTED;
  flags = namespace_flags(namespaces);
  if (flags == 0)
    return ERROR_NONE;
  return unshare(flags) == 0 ? ERROR_NONE : ERROR_NAMESPACE_CREATE;
}
