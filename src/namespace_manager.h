#ifndef YAOCI_NAMESPACE_MANAGER_H
#define YAOCI_NAMESPACE_MANAGER_H

#include "yaoci/errors.h"

enum process_namespace {
  PROCESS_NAMESPACE_MOUNT = 1u << 0,
  PROCESS_NAMESPACE_UTS = 1u << 1,
  PROCESS_NAMESPACE_IPC = 1u << 2,
  PROCESS_NAMESPACE_NETWORK = 1u << 3,
  PROCESS_NAMESPACE_CGROUP = 1u << 4,
  PROCESS_NAMESPACE_TIME = 1u << 5,
  PROCESS_NAMESPACE_PID = 1u << 6,
  PROCESS_NAMESPACE_USER = 1u << 7,
};

/** Enter the namespaces requested by a process configuration. */
enum error_code enter_namespaces(unsigned namespaces);

/** Return clone flags for namespaces created with the child process. */
int namespace_clone_flags(unsigned namespaces);

#endif /* YAOCI_NAMESPACE_MANAGER_H */
