#include <string.h>
#include "cmd_support.h"
#include "yaoci/dp.h"

#include "output.h"

int fail_command(const char *command, enum error_code error) {
  print_command_error(command, error);
  return 125;
}

int fail_command_detail(const char *command, enum error_code error,
                        struct error_detail detail) {
  print_command_error_detail(command, error, detail);
  return 125;
}

bool rootless_enabled(const struct global_options *global) {
  if (global->rootless != NULL && strcmp(global->rootless, "true") == 0)
    return true;
  if (global->rootless != NULL && strcmp(global->rootless, "false") == 0)
    return false;
  return dp_unprivileged();
}
