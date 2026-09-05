#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

#include "yaoci/dp.h"

struct dp_terminal_pair dp_open_terminal(void) {
  struct dp_terminal_pair result = {-1, -1, ERROR_NONE};
  char *name;

  result.master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
  if (result.master == -1) {
    result.error = ERROR_TERMINAL_CREATE;
    return result;
  }
  if (grantpt(result.master) == -1 || unlockpt(result.master) == -1) {
    close(result.master);
    result.master = -1;
    result.error = ERROR_TERMINAL_CREATE;
    return result;
  }
  name = ptsname(result.master);
  if (name == NULL) {
    close(result.master);
    result.master = -1;
    result.error = ERROR_TERMINAL_CREATE;
    return result;
  }
  result.slave = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
  if (result.slave == -1) {
    close(result.master);
    result.master = -1;
    result.error = ERROR_TERMINAL_CREATE;
  }
  return result;
}

enum error_code dp_close_terminal(int descriptor) {
  return descriptor >= 0 && close(descriptor) == -1 ? ERROR_TERMINAL_CLOSE
                                                    : ERROR_NONE;
}
