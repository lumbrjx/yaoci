#ifndef YAOCI_LOGGING_H
#define YAOCI_LOGGING_H

/* Configure process logging from already-parsed global options. */
int configure_runtime_log(const char *path);

/* Capture argv and expose the debug log path to command handlers. */
int configure_debug_capture(const char *path, int argc, char *argv[]);

#endif /* YAOCI_LOGGING_H */
