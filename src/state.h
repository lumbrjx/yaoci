#ifndef YAOCI_STATE_H
#define YAOCI_STATE_H

#include <stdbool.h>

#include "yaoci/process.h"
#include "yaoci/errors.h"

#define CONTAINER_STATE_TEXT_MAX 4096

enum container_status {
  CONTAINER_CREATED,
  CONTAINER_RUNNING,
  CONTAINER_STOPPED,
};

struct container_state {
  char id[CONTAINER_STATE_TEXT_MAX];
  char bundle[CONTAINER_STATE_TEXT_MAX];
  struct process_identity process;
  struct cgroup_identity cgroup;
  int execution_channel;
  enum container_status status;
};

/** Locked state loaded and reconciled for one complete command. */
struct state_session {
  struct container_state state;
  int root_handle;
  int container_handle;
  enum error_code error;
};

/** Exclusively persist a new container state. */
enum error_code add_state(const char *root,
                          const struct container_state *state);

/** Open, lock, load, and reconcile one container state. */
struct state_session open_state(const char *root, const char *container_id);

/** Persist the transition from CREATED to RUNNING. */
enum error_code mark_state_running(struct state_session *session);

/** Persist the transition to STOPPED. */
enum error_code mark_state_stopped(struct state_session *session);

/** Remove the state file and its locked container directory. */
enum error_code delete_state(struct state_session *session);

/** Release a state session and its lock. */
void close_state(struct state_session *session);

/** Initialize a state record from command-owned strings and process identity. */
enum error_code init_state(struct container_state *state,
                           const char *container_id, const char *bundle,
                           struct process_identity process,
                           struct cgroup_identity cgroup,
                           int execution_channel);

#endif /* YAOCI_STATE_H */
