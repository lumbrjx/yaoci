#ifndef YAOCI_PROCESS_RESOURCES_H
#define YAOCI_PROCESS_RESOURCES_H

#include <stdbool.h>

#include "yaoci/errors.h"

/** Descriptors acquired before creating a container process. */
struct creation_files {
  int rootfs;
  int errors[2];
  int start_gate[2];
  /** Parent-to-child release for runtime hooks; -1 when no hooks need it. */
  int hook_gate[2];
  int terminal_master;
  int terminal_slave;
  enum error_code error;
};

/** Acquire rootfs, process handoff, and optional terminal resources. */
struct creation_files open_creation_files(const char *rootfs, bool terminal,
                                          bool hook_gate);

/** Close every resource held by a creation bundle. */
void close_creation_files(struct creation_files files);

#endif /* YAOCI_PROCESS_RESOURCES_H */
