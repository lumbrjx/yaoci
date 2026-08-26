#define _POSIX_C_SOURCE 200809L

#include <stdio.h>

#include "logging.h"
#include "parse.h"
#include "router.h"

int main(int argc, char *argv[]) {
  struct command_request request;
  const char *parse_error;

  if (parse_command_line(argc, argv, &request, &parse_error) != 0) {
    fprintf(stderr, "yaoci: %s\n", parse_error);
    return 2;
  }

  if (configure_runtime_log(request.global.log_path) != 0) {
    fprintf(stderr, "yaoci: cannot open log file\n");
    return 125;
  }
  if (configure_debug_capture(request.global.debug_log_path, argc, argv) != 0) {
    fprintf(stderr, "yaoci: cannot open debug log file\n");
    return 125;
  }

  return route_command(&request);
}
