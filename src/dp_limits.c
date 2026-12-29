#include <stdint.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>

#include "yaoci/dp.h"
#include "yaoci/process.h"

/** Match OCI resource names to the Linux limit installed in the child. */
static int limit_resource(const char *name) {
  static const struct {
    const char *name;
    int resource;
  } resources[] = {
      {"RLIMIT_AS", RLIMIT_AS},           {"RLIMIT_CORE", RLIMIT_CORE},
      {"RLIMIT_CPU", RLIMIT_CPU},         {"RLIMIT_DATA", RLIMIT_DATA},
      {"RLIMIT_FSIZE", RLIMIT_FSIZE},     {"RLIMIT_LOCKS", RLIMIT_LOCKS},
      {"RLIMIT_MEMLOCK", RLIMIT_MEMLOCK}, {"RLIMIT_MSGQUEUE", RLIMIT_MSGQUEUE},
      {"RLIMIT_NICE", RLIMIT_NICE},       {"RLIMIT_NOFILE", RLIMIT_NOFILE},
      {"RLIMIT_NPROC", RLIMIT_NPROC},     {"RLIMIT_RSS", RLIMIT_RSS},
      {"RLIMIT_RTPRIO", RLIMIT_RTPRIO},   {"RLIMIT_RTTIME", RLIMIT_RTTIME},
      {"RLIMIT_SIGPENDING", RLIMIT_SIGPENDING},
      {"RLIMIT_STACK", RLIMIT_STACK},
  };
  size_t index;

  if (name == NULL)
    return -1;
  for (index = 0; index < sizeof(resources) / sizeof(resources[0]); index++) {
    if (strcmp(name, resources[index].name) == 0)
      return resources[index].resource;
  }
  return -1;
}

/**
 * Check process.rlimits before they are applied.
 *
 * Rejects when:
 *   - there are more than PROCESS_LIMIT_MAX (16) entries
 *   - a name is not one of the RLIMIT_* names in limit_resource
 *   - soft is above hard (setrlimit would fail with EINVAL)
 *   - hard is above RLIM_INFINITY
 *   - the same name appears twice (which one would win is unclear)
 */
enum error_code dp_validate_limits(const struct process_limit *limits,
                                   size_t count) {
  size_t index;

  if (count > PROCESS_LIMIT_MAX || (count != 0 && limits == NULL))
    return ERROR_PROCESS_LIMIT_CONFIG;
  for (index = 0; index < count; index++) {
    size_t previous;

    if (limit_resource(limits[index].name) < 0 ||
        limits[index].soft > limits[index].hard ||
        limits[index].hard > (uint64_t)RLIM_INFINITY)
      return ERROR_PROCESS_LIMIT_CONFIG;
    for (previous = 0; previous < index; previous++) {
      if (strcmp(limits[index].name, limits[previous].name) == 0)
        return ERROR_PROCESS_LIMIT_CONFIG;
    }
  }
  return ERROR_NONE;
}

enum error_code dp_set_limits(const struct process_limit *limits, size_t count) {
  size_t index;
  enum error_code error = dp_validate_limits(limits, count);

  if (error)
    return error;
  for (index = 0; index < count; index++) {
    struct rlimit value = {.rlim_cur = (rlim_t)limits[index].soft,
                           .rlim_max = (rlim_t)limits[index].hard};

    if (setrlimit(limit_resource(limits[index].name), &value) == -1)
      return dp_record_failure(ERROR_PROCESS_LIMIT, "setrlimit",
                               limits[index].name);
  }
  return ERROR_NONE;
}

enum error_code dp_set_no_new_privileges(bool enabled) {
  if (!enabled)
    return ERROR_NONE;
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == -1)
    return dp_record_failure(ERROR_PROCESS_PRIVILEGES, "prctl",
                             "PR_SET_NO_NEW_PRIVS");
  return ERROR_NONE;
}
