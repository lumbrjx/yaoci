#ifndef YAOCI_CMD_H
#define YAOCI_CMD_H

#include <stdbool.h>

enum command {
  COMMAND_UNKNOWN,
  COMMAND_HELP,
  COMMAND_CREATE,
  COMMAND_START,
  COMMAND_STATE,
  COMMAND_KILL,
  COMMAND_DELETE,
  COMMAND_VERSION,
};

struct global_options {
  const char *root;
  const char *log_path;
  const char *log_format;
  const char *debug_log_path;
  bool systemd_cgroup;
  /** "true", "false" or "auto"/NULL (rootless when not running as root). */
  const char *rootless;
};

struct create_options {
  const char *bundle;
  const char *container_id;
  const char *console_socket;
  const char *pidfd_socket;
  const char *pid_file;
  unsigned preserve_fds;
  bool no_pivot;
};

struct start_options {
  const char *container_id;
};

struct state_options {
  const char *container_id;
};

struct kill_options {
  const char *container_id;
  const char *signal;
  bool all;
};

struct delete_options {
  const char *container_id;
  bool force;
};

union command_options {
  struct create_options create;
  struct start_options start;
  struct state_options state;
  struct kill_options kill;
  struct delete_options delete;
};

struct command_request {
  const char *program;
  struct global_options global;
  enum command command;
  union command_options options;
};

/** Execute the create use case through process operations and state storage. */
int cmd_create(const struct global_options *global,
                   const struct create_options *options);

/** Execute the start use case and persist its completed transition. */
int cmd_start(const struct global_options *global,
                  const struct start_options *options);

/** Reconcile and report the requested container state. */
int cmd_state(const struct global_options *global,
                  const struct state_options *options);

/** Signal the identity-checked container process. */
int cmd_kill(const struct global_options *global,
                 const struct kill_options *options);

/** Delete stopped state, terminating the process first when forced. */
int cmd_delete(const struct global_options *global,
                   const struct delete_options *options);

#endif /* YAOCI_CMD_H */
