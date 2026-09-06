#include "cmd_support.h"

#include "logging.h"

int fail_command(const char *command, enum error_code error) {
  log_command_error(command, error);
  return 125;
}
