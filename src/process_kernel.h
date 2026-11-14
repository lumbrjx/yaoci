#ifndef YAOCI_PROCESS_KERNEL_H
#define YAOCI_PROCESS_KERNEL_H

#include <stdbool.h>
#include <sys/types.h>

#include "yaoci/dp.h"
#include "yaoci/errors.h"
#include "yaoci/process.h"

/** Current kernel observation for one process identifier. */
struct process_observation {
  struct process_identity identity;
  bool zombie;
  enum error_code error;
};

/** Read a process identity and zombie state from procfs. */
struct process_observation observe_process(pid_t process);

/** Wait for a child to reach the stopped create handoff. */
enum error_code wait_process_stopped(pid_t process);

/** Kill a child process and collect its exit status. */
enum error_code terminate_child_process(pid_t process);

/**
 * Kill the exact process a handle refers to and wait until it has exited.
 * Works for children (reaped) and for processes this runtime does not own.
 */
enum error_code terminate_verified_process(
    const struct dp_process_handle *handle, pid_t process);

/** Collect a child that has already terminated. */
enum error_code collect_child_process(pid_t process);

#endif /* YAOCI_PROCESS_KERNEL_H */
