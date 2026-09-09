#ifndef YAOCI_LOGGING_H
#define YAOCI_LOGGING_H

#include "yaoci/errors.h"
#include "yaoci/oci_config.h"

/** Configure the destination and format used for runtime diagnostics. */
enum error_code configure_runtime_log(const char *path, const char *format);

/** Deliver one diagnostic using the configured runtime log format. */
enum error_code log_runtime_error(const char *command, const char *message);

/** Capture argv and retain the debug log path for later records. */
enum error_code configure_debug_capture(const char *path, int argc,
                                        char *argv[]);

/** Append a loaded OCI configuration to the configured debug capture. */
enum error_code capture_config(const oci_config *config);

#endif /* YAOCI_LOGGING_H */
