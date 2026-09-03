#ifndef YAOCI_COMMAND_H
#define YAOCI_COMMAND_H

#include "commands.h"
#include "state.h"

/** Report a command error and return the runtime failure status. */
int fail_command(const char *command, enum error_code error);

/** Load container state and persist any observed lifecycle change. */
enum error_code reconcile_container(const struct global_options *global,
                                    const char *container_id,
                                    struct container_state *state);

#endif /* YAOCI_COMMAND_H */
