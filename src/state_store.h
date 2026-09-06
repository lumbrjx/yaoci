#ifndef YAOCI_STATE_STORE_H
#define YAOCI_STATE_STORE_H

#include <stdbool.h>

#include "state.h"

/** Open the descriptor-relative storage held by a state session. */
enum error_code open_state_store(struct state_session *session,
                                 const char *root, const char *container_id,
                                 bool create);

/** Decode state.json from a locked state session. */
enum error_code read_state_store(struct state_session *session,
                                 const char *container_id);

/** Encode and durably replace state.json in a locked state session. */
enum error_code write_state_store(struct state_session *session);

/** Remove state.json and its locked container directory. */
enum error_code delete_state_store(struct state_session *session);

/** Release the storage descriptors held by a state session. */
void close_state_store(struct state_session *session);

#endif /* YAOCI_STATE_STORE_H */
