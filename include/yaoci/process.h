#ifndef YAOCI_PROCESS_H
#define YAOCI_PROCESS_H

#include <stdint.h>

/** Borrowed settings used to prepare and execute a process. */
struct process_settings {
  char **arguments;
  char **environment;
  const char *directory;
};

/** Process ID paired with the kernel marker that identifies its lifetime. */
struct process_identity {
  int64_t id;
  uint64_t started_at;
};

/** Result of comparing a saved process identity with the current system. */
enum process_status {
  PROCESS_ALIVE,
  PROCESS_GONE,
};

#endif /* YAOCI_PROCESS_H */
