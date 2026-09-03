#ifndef YAOCI_STATE_JSON_H
#define YAOCI_STATE_JSON_H

#include <json-c/json.h>

#include "state.h"

/** JSON document produced while encoding one state record. */
struct state_encoding {
  json_object *json;
  enum error_code error;
};

/** Encode one container state as its private JSON representation. */
struct state_encoding encode_state(const struct container_state *state);

/** Decode and validate one container state JSON object. */
enum error_code decode_state(json_object *json, const char *container_id,
                             struct container_state *state);

#endif /* YAOCI_STATE_JSON_H */
