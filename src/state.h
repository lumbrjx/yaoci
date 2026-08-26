#ifndef YAOCI_STATE_H
#define YAOCI_STATE_H

#include <stdbool.h>
#include <sys/types.h>

enum container_status {
  CONTAINER_CREATED,
  CONTAINER_RUNNING,
  CONTAINER_STOPPED,
};

struct container_state {
  char *id;
  char *bundle;
  pid_t pid;
  unsigned long long pid_start_time;
  enum container_status status;
};

void container_state_init(struct container_state *state);
void container_state_reset(struct container_state *state);

/* Create a new, exclusive state directory and write its state.json file. */
int container_state_create(const char *root, const struct container_state *state);

/* Load or atomically replace state.json for a known container. */
int container_state_load(const char *root, const char *id,
                         struct container_state *state);
int container_state_write(const char *root, const struct container_state *state);

/* Remove a container's state directory. It must contain only state.json. */
int container_state_delete(const char *root, const char *id);

/* Mark a live container stopped when its recorded process no longer matches. */
int container_state_reconcile(struct container_state *state, bool *changed);

#endif /* YAOCI_STATE_H */
