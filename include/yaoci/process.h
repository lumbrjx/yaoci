#ifndef YAOCI_PROCESS_H
#define YAOCI_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/** User and groups assigned to a process before it executes. */
struct user_settings {
  uid_t uid;
  gid_t gid;
  gid_t *groups;
  size_t group_count;
  bool configured;
};

/** Borrowed settings used to prepare and execute a process. */
struct process_settings {
  char **arguments;
  char **environment;
  const char *directory;
  struct user_settings user;
  bool terminal;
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
