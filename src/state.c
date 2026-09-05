#include <stdio.h>
#include <string.h>

#include "state.h"

/** Copy text into bounded state-owned storage. */
static enum error_code set_text(char *destination, size_t capacity,
                                const char *source) {
  int length;

  if (source == NULL)
    return ERROR_STATE_INVALID;
  length = snprintf(destination, capacity, "%s", source);
  return length < 0 || (size_t)length >= capacity ? ERROR_STATE_INVALID
                                                  : ERROR_NONE;
}

enum error_code init_state(struct container_state *state,
                           const char *container_id, const char *bundle,
                           struct process_identity process,
                           int execution_channel) {
  enum error_code error;

  if (state == NULL || execution_channel < 0)
    return ERROR_INVALID_ARGUMENT;
  memset(state, 0, sizeof(*state));
  error = set_text(state->id, sizeof(state->id), container_id);
  if (!error)
    error = set_text(state->bundle, sizeof(state->bundle), bundle);
  if (error)
    return error;
  state->process = process;
  state->execution_channel = execution_channel;
  state->status = CONTAINER_CREATED;
  return ERROR_NONE;
}

bool sync_state(struct container_state *state,
                enum process_status process_status) {
  if (state == NULL || state->status == CONTAINER_STOPPED ||
      process_status == PROCESS_ALIVE)
    return false;
  state->status = CONTAINER_STOPPED;
  return true;
}
