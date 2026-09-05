#include <errno.h>
#include <time.h>

#include "yaoci/dp.h"

/** Read monotonic time in milliseconds for a delivery deadline. */
static long long dp_now_ms(void) {
  struct timespec now;

  if (clock_gettime(CLOCK_MONOTONIC, &now) == -1)
    return -1;
  return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

enum error_code dp_run(dp_action action, void *context,
                       struct dp_policy policy) {
  unsigned attempt;
  long long start;
  long long deadline;
  struct dp_attempt result;

  if (action == NULL || policy.attempts == 0)
    return ERROR_INVALID_ARGUMENT;
  start = dp_now_ms();
  if (start < 0)
    return ERROR_PROCESS_INSPECT;
  deadline = start + policy.timeout_ms;
  for (attempt = 0; attempt < policy.attempts; attempt++) {
    result = action(context);
    if (!result.error || !result.retry)
      return result.error;
    if (attempt + 1 == policy.attempts || dp_now_ms() >= deadline)
      return result.error;
  }
  return ERROR_PROCESS_TIMEOUT;
}
