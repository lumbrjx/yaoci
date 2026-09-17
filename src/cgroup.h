#ifndef YAOCI_CGROUP_H
#define YAOCI_CGROUP_H

#include "yaoci/dp.h"
#include "yaoci/process.h"

/** Prepared cgroup held while a process is being created. */
struct cgroup_handle {
  struct cgroup_identity identity;
  struct dp_cgroup storage;
  char slice[PROCESS_CGROUP_UNIT_MAX + 1];
  enum error_code error;
};

/** Prepare the configured cgroup backend without publishing container state. */
struct cgroup_handle prepare_cgroup(struct cgroup_settings settings);

/** Place a process in its prepared cgroup and verify membership. */
enum error_code join_cgroup(struct cgroup_handle *handle, pid_t process);

/** Close a prepared handle without removing its cgroup. */
void close_cgroup(struct cgroup_handle *handle);

/** Remove a runtime-owned cgroup after its processes have exited. */
enum error_code remove_cgroup(struct cgroup_identity cgroup);

#endif /* YAOCI_CGROUP_H */
