#ifndef YAOCI_OPS_H
#define YAOCI_OPS_H

#include "yaoci/errors.h"
#include "yaoci/process.h"

/** Create a configured, stopped process inside rootfs and verify its identity. */
enum error_code create_process(struct process_settings settings,
                               const char *rootfs,
                               struct process_identity *process);

/** Continue a process after verifying that its identity still matches. */
enum error_code start_process(const struct process_identity *process);

/** Send a named or numeric signal to an identity-checked process. */
enum error_code signal_process(const struct process_identity *process,
                               const char *signal_name);

/** Terminate a process if its persisted identity is still current. */
enum error_code terminate_process(const struct process_identity *process);

/** Determine whether a persisted process identity is still alive. */
enum error_code check_process(const struct process_identity *process,
                              enum process_status *status);

#endif /* YAOCI_OPS_H */
