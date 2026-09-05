#ifndef YAOCI_OPS_H
#define YAOCI_OPS_H

#include "yaoci/errors.h"
#include "yaoci/process.h"

/** Create a configured, stopped process and return its verified identity. */
struct process_result create_process(struct process_request request);

/** Execute a stopped process and confirm that its program was replaced. */
enum error_code start_process(struct process_identity process,
                              int execution_channel);

/** Send a named or numeric signal to an identity-checked process. */
enum error_code signal_process(struct process_identity process,
                               const char *signal_name);

/** Terminate a process if its persisted identity is still current. */
enum error_code terminate_process(struct process_identity process);

/** Determine whether a persisted process identity is still alive. */
struct process_check check_process(struct process_identity process);

#endif /* YAOCI_OPS_H */
