#ifndef YAOCI_LOGGING_H
#define YAOCI_LOGGING_H

#include "yaoci/errors.h"
#include "yaoci/oci_config.h"

/** Configure process logging from already-parsed global options. */
int configure_runtime_log(const char *path);

/** Capture argv and retain the debug log path for later records. */
int configure_debug_capture(const char *path, int argc, char *argv[]);

/** Write a command-scoped runtime error. */
void log_command_error(const char *command, enum error_code error);

/** Append a loaded OCI configuration to the configured debug capture. */
enum error_code capture_config(const oci_config *config);

#endif /* YAOCI_LOGGING_H */
