#ifndef YAOCI_PROCESS_SPAWN_H
#define YAOCI_PROCESS_SPAWN_H

#include <stddef.h>
#include <sys/types.h>

#include "process_resources.h"
#include "yaoci/process.h"

/** Child PID and parent endpoints returned by process creation. */
struct child_handoff {
  pid_t child;
  int error_channel;
  int execution_channel;
  int start_gate;
  int terminal_master;
  /** Release for the child's runtime-hook pause; -1 when none is used. */
  int hook_gate;
  enum error_code error;
};

/** Spawn a process using fork or clone according to its namespace policy. */
struct child_handoff spawn_process(struct process_request request,
                                   struct creation_files files, char *stack,
                                   size_t stack_size);

/** Confirm the stopped handoff and return the process identity. */
struct process_result confirm_process(struct process_request request,
                                      struct child_handoff handoff);

#endif /* YAOCI_PROCESS_SPAWN_H */
