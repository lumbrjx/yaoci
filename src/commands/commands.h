#ifndef YAOCI_COMMANDS_H
#define YAOCI_COMMANDS_H

#include <stdbool.h>

typedef enum {
  COMMAND_UNKNOWN,
  COMMAND_HELP,
  COMMAND_CREATE,
  COMMAND_START,
  COMMAND_STATE,
  COMMAND_KILL,
  COMMAND_DELETE,
  COMMAND_VERSION,
} command_t;

struct global_options {
  const char *root;
  const char *log_path;
  const char *log_format;
  const char *rootless;
  const char *debug_log_path;
  bool debug;
  bool systemd_cgroup;
};

struct create_options {
  const char *bundle;
  const char *container_id;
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
  command_t command;
  union command_options options;
};

int create_command(const struct create_options *options);
int start_command(const struct start_options *options);
int state_command(const struct state_options *options);
int kill_command(const struct kill_options *options);
int delete_command(const struct delete_options *options);

#endif /* YAOCI_COMMANDS_H */
