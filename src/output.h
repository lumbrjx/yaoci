#ifndef YAOCI_OUTPUT_H
#define YAOCI_OUTPUT_H

#include "state.h"
#include "yaoci/errors.h"

/** Write the public OCI state command response. */
enum error_code print_state(const struct container_state *state);

#endif /* YAOCI_OUTPUT_H */
