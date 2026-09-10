#ifndef YAOCI_OUTPUT_H
#define YAOCI_OUTPUT_H

#include "state.h"
#include "yaoci/errors.h"

/** Write the command-line usage summary. */
enum error_code print_usage(const char *program);

/** Write the runtime version. */
enum error_code print_version(void);

/** Write one yaoci-prefixed diagnostic. */
enum error_code print_error(const char *message);

/** Write one command-scoped runtime diagnostic. */
enum error_code print_command_error(const char *command,
                                    enum error_code error);

/** Write a command error with its platform operation and subject. */
enum error_code print_command_error_detail(const char *command,
                                           enum error_code error,
                                           struct error_detail detail);

/** Write the public OCI state command response. */
enum error_code print_state(const struct container_state *state);

#endif /* YAOCI_OUTPUT_H */
