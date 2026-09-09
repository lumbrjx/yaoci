#include "logging.h"
#include "output.h"
#include "parse.h"
#include "router.h"

int main(int argc, char *argv[]) {
  struct command_request request;
  enum error_code error;
  const char *parse_error;

  if (parse_command_line(argc, argv, &request, &parse_error) != 0) {
    print_error(parse_error);
    return 2;
  }

  error = configure_runtime_log(request.global.log_path,
                                request.global.log_format);
  if (error) {
    print_error(error_message(error));
    return 125;
  }
  error = configure_debug_capture(request.global.debug_log_path, argc, argv);
  if (error) {
    print_error(error_message(error));
    return 125;
  }

  return route_command(&request);
}
