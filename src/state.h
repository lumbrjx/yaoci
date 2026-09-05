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
  int execution_channel;
  enum container_status status;
};

/** Exclusively persist a new container state. */
enum error_code add_state(const char *root,
                          const struct container_state *state);

/** Load and validate a container state. */
enum error_code load_state(const char *root, const char *container_id,
                           struct container_state *state);

/** Atomically replace an existing container state. */
enum error_code save_state(const char *root,
                           const struct container_state *state);

/** Remove a container state and its directory. */
enum error_code remove_state(const char *root, const char *container_id);

/** Mark state stopped when the process is gone. */
bool sync_state(struct container_state *state,
                enum process_status process_status);

/** Initialize a state record from command-owned strings and process identity. */
enum error_code init_state(struct container_state *state,
                           const char *container_id, const char *bundle,
                           struct process_identity process,
                           int execution_channel);

#endif /* YAOCI_STATE_H */
