#include <stdio.h>
#include <string.h>

#include "state.h"
#include "state_store.h"
#include "yaoci/process.h"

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
                           struct cgroup_identity cgroup,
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
  state->cgroup = cgroup;
  state->execution_channel = execution_channel;
  state->status = CONTAINER_CREATED;
  return ERROR_NONE;
}

enum error_code add_state(const char *root,
                          const struct container_state *state) {
  struct state_session session = {
      .root_handle = -1, .container_handle = -1};
  enum error_code error;

  if (state == NULL)
    return ERROR_INVALID_ARGUMENT;
  error = open_state_store(&session, root, state->id, true);
  if (!error) {
    session.state = *state;
    error = write_state_store(&session);
  }
  if (error && session.container_handle >= 0)
    delete_state_store(&session);
  close_state_store(&session);
  return error;
}

/** Reconcile a loaded state with the process currently observed by the OS. */
static enum error_code reconcile_state(struct state_session *session) {
  struct process_check process;

  if (session->state.status == CONTAINER_STOPPED)
    return ERROR_NONE;
  process = check_process(session->state.process);
  if (process.error)
    return process.error;
  if (process.status == PROCESS_ALIVE)
    return ERROR_NONE;
  session->state.status = CONTAINER_STOPPED;
  return write_state_store(session);
}

struct state_session open_state(const char *root, const char *container_id) {
  struct state_session session = {
      .root_handle = -1, .container_handle = -1};

  session.error = open_state_store(&session, root, container_id, false);
  if (!session.error)
    session.error = read_state_store(&session, container_id);
  if (!session.error)
    session.error = reconcile_state(&session);
  if (session.error)
    close_state_store(&session);
  return session;
}

/** Change status and restore the in-memory value when persistence fails. */
static enum error_code save_status(struct state_session *session,
                                   enum container_status status) {
  enum container_status previous;
  enum error_code error;

  if (session == NULL || session->container_handle < 0)
    return ERROR_INVALID_ARGUMENT;
  previous = session->state.status;
  session->state.status = status;
  error = write_state_store(session);
  if (error)
    session->state.status = previous;
  return error;
}

enum error_code mark_state_running(struct state_session *session) {
  if (session == NULL || session->state.status != CONTAINER_CREATED)
    return ERROR_CONTAINER_NOT_CREATED;
  return save_status(session, CONTAINER_RUNNING);
}

enum error_code mark_state_stopped(struct state_session *session) {
  if (session == NULL)
    return ERROR_INVALID_ARGUMENT;
  if (session->state.status == CONTAINER_STOPPED)
    return ERROR_NONE;
  return save_status(session, CONTAINER_STOPPED);
}

enum error_code delete_state(struct state_session *session) {
  if (session == NULL || session->container_handle < 0)
    return ERROR_INVALID_ARGUMENT;
  return delete_state_store(session);
}

void close_state(struct state_session *session) {
  close_state_store(session);
}
