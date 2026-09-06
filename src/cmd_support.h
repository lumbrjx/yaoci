#ifndef YAOCI_CMD_SUPPORT_H
#define YAOCI_CMD_SUPPORT_H

#include "cmd.h"
#include "yaoci/errors.h"

/** Report a command error and return the runtime failure status. */
int fail_command(const char *command, enum error_code error);

#endif /* YAOCI_CMD_SUPPORT_H */
