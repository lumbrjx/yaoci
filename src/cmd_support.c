#include "cmd_support.h"

#include "output.h"

int fail_command(const char *command, enum error_code error) {
  print_command_error(command, error);
  return 125;
}
