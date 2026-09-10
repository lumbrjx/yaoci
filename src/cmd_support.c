#include "cmd_support.h"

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
