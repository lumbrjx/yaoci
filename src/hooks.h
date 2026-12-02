#ifndef YAOCI_HOOKS_H
#define YAOCI_HOOKS_H

#include <stdint.h>

#include "yaoci/errors.h"
#include "yaoci/process.h"

/** Run every hook of one stage in order, stopping at the first failure. */
enum error_code run_hook_list(const struct hook_list *list, const char *id,
                              const char *bundle, const char *status,
                              int64_t pid);

/** Milliseconds a stage may take: the sum of its timeouts and defaults. */
unsigned hook_list_budget_ms(const struct hook_list *list);

/** Whether any hook must run during CREATE or START inside the handoff. */
bool hooks_need_handoff(const struct hooks_settings *hooks);

#endif /* YAOCI_HOOKS_H */
