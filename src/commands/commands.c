#include <stdio.h>

#include "commands.h"

static int command_not_implemented(const char *name) {
  fprintf(stderr, "yaoci: %s: not implemented\n", name);
  return 125;
}

int start_command(const struct start_options *options) {
  (void)options;
  return command_not_implemented("start");
}

int state_command(const struct state_options *options) {
  (void)options;
  return command_not_implemented("state");
}

int kill_command(const struct kill_options *options) {
  (void)options;
  return command_not_implemented("kill");
}

int delete_command(const struct delete_options *options) {
  (void)options;
  return command_not_implemented("delete");
}
