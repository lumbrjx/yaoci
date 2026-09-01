#ifndef YAOCI_PROCESS_H
#define YAOCI_PROCESS_H

#include <stdint.h>

struct process_identity {
  int64_t id;
  uint64_t started_at;
};

enum process_status {
  PROCESS_ALIVE,
  PROCESS_GONE,
};

#endif /* YAOCI_PROCESS_H */
