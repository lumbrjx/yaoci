#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <errno.h>
#include <linux/ioprio.h>
#include <linux/sched.h>
#include <linux/sched/types.h>
#include <sched.h>
#include <stdbool.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <unistd.h>

#include "yaoci/dp.h"
#include "yaoci/process.h"

#define UMASK_MAX 0777U
#define IOPRIO_LEVEL_MAX 7

/** One OCI scheduler policy name and its kernel value. */
struct policy_name {
  const char *name;
  int policy;
};

static const struct policy_name policies[] = {
    {"SCHED_OTHER", SCHED_OTHER},   {"SCHED_FIFO", SCHED_FIFO},
    {"SCHED_RR", SCHED_RR},         {"SCHED_BATCH", SCHED_BATCH},
    {"SCHED_IDLE", SCHED_IDLE},     {"SCHED_DEADLINE", SCHED_DEADLINE}};

/** Translate a policy name, or return -1 when it is unknown. */
static int policy_value(const char *name) {
  size_t index;

  if (name == NULL)
    return -1;
  for (index = 0; index < sizeof(policies) / sizeof(policies[0]); index++) {
    if (strcmp(name, policies[index].name) == 0)
      return policies[index].policy;
  }
  return -1;
}

/**
 * Translate a scheduler flag name. Utilization clamps need values the OCI
 * schema cannot express, so they are not accepted.
 */
static bool flag_value(const char *name, uint64_t *flag) {
  static const struct {
    const char *name;
    uint64_t flag;
  } flags[] = {{"SCHED_FLAG_RESET_ON_FORK", SCHED_FLAG_RESET_ON_FORK},
               {"SCHED_FLAG_RECLAIM", SCHED_FLAG_RECLAIM},
               {"SCHED_FLAG_DL_OVERRUN", SCHED_FLAG_DL_OVERRUN},
               {"SCHED_FLAG_KEEP_POLICY", SCHED_FLAG_KEEP_POLICY},
               {"SCHED_FLAG_KEEP_PARAMS", SCHED_FLAG_KEEP_PARAMS}};
  size_t index;

  if (name == NULL)
    return false;
  for (index = 0; index < sizeof(flags) / sizeof(flags[0]); index++) {
    if (strcmp(name, flags[index].name) == 0) {
      *flag = flags[index].flag;
      return true;
    }
  }
  return false;
}

/** Combine the configured flag names, or report an unknown or null name. */
static bool combine_flags(const struct scheduler_settings *settings,
                          uint64_t *combined) {
  size_t index;

  *combined = 0;
  if (settings->flag_count != 0 && settings->flags == NULL)
    return false;
  for (index = 0; index < settings->flag_count; index++) {
    uint64_t flag;

    if (!flag_value(settings->flags[index], &flag))
      return false;
    *combined |= flag;
  }
  return true;
}

/**
 * Check process.scheduler before sched_setattr.
 *
 * Accepts nothing configured. Otherwise rejects when:
 *   - the policy is not one of the names in `policies`
 *   - a flag is unknown (utilization clamps are refused on purpose)
 *   - nice is outside -20..19
 *   - SCHED_FIFO/SCHED_RR priority is outside 1..99,
 *     or another policy has a non-zero priority
 *   - SCHED_DEADLINE does not have 0 < runtime <= deadline <= period,
 *     or another policy sets runtime, deadline or period
 * These are the kernel's own rules; checking them here turns a vague
 * EINVAL in the child into a clear config error.
 */
enum error_code dp_validate_scheduler(const struct scheduler_settings *settings) {
  int policy;
  uint64_t flags;

  if (settings == NULL || !settings->configured)
    return ERROR_NONE;
  policy = policy_value(settings->policy);
  if (policy == -1 || !combine_flags(settings, &flags))
    return ERROR_PROCESS_SCHEDULER_CONFIG;
  if (settings->nice_present && (settings->nice < -20 || settings->nice > 19))
    return ERROR_PROCESS_SCHEDULER_CONFIG;
  if (policy == SCHED_FIFO || policy == SCHED_RR) {
    if (settings->priority < 1 || settings->priority > 99)
      return ERROR_PROCESS_SCHEDULER_CONFIG;
  } else if (settings->priority != 0) {
    return ERROR_PROCESS_SCHEDULER_CONFIG;
  }
  if (policy == SCHED_DEADLINE) {
    if (settings->runtime == 0 || settings->runtime > settings->deadline ||
        settings->deadline > settings->period)
      return ERROR_PROCESS_SCHEDULER_CONFIG;
  } else if (settings->runtime != 0 || settings->deadline != 0 ||
             settings->period != 0) {
    return ERROR_PROCESS_SCHEDULER_CONFIG;
  }
  return ERROR_NONE;
}

enum error_code dp_apply_scheduler(const struct scheduler_settings *settings) {
  struct sched_attr attributes;
  uint64_t flags;
  enum error_code error = dp_validate_scheduler(settings);

  if (error || settings == NULL || !settings->configured)
    return error;
  if (!combine_flags(settings, &flags))
    return ERROR_PROCESS_SCHEDULER_CONFIG;
  memset(&attributes, 0, sizeof(attributes));
  attributes.size = sizeof(attributes);
  attributes.sched_policy = (uint32_t)policy_value(settings->policy);
  attributes.sched_flags = flags;
  attributes.sched_nice = settings->nice_present ? settings->nice : 0;
  attributes.sched_priority = (uint32_t)settings->priority;
  attributes.sched_runtime = settings->runtime;
  attributes.sched_deadline = settings->deadline;
  attributes.sched_period = settings->period;
  if (syscall(SYS_sched_setattr, 0, &attributes, 0) == -1)
    return dp_record_failure(ERROR_PROCESS_SCHEDULER, "sched_setattr",
                             settings->policy);
  return ERROR_NONE;
}

/** Translate an OCI I/O class name, or return -1 when it is unknown. */
static int io_class_value(const char *name) {
  if (name == NULL)
    return -1;
  if (strcmp(name, "IOPRIO_CLASS_RT") == 0)
    return IOPRIO_CLASS_RT;
  if (strcmp(name, "IOPRIO_CLASS_BE") == 0)
    return IOPRIO_CLASS_BE;
  if (strcmp(name, "IOPRIO_CLASS_IDLE") == 0)
    return IOPRIO_CLASS_IDLE;
  return -1;
}

/**
 * Check process.ioPriority. Accepts nothing configured. Otherwise rejects
 * a class other than IOPRIO_CLASS_RT, _BE or _IDLE, or a level outside
 * 0..7 (0 is the highest priority within the class).
 */
enum error_code dp_validate_io_priority(
    const struct io_priority_settings *settings) {
  if (settings == NULL || !settings->configured)
    return ERROR_NONE;
  if (io_class_value(settings->class_name) == -1 || settings->priority < 0 ||
      settings->priority > IOPRIO_LEVEL_MAX)
    return ERROR_PROCESS_IOPRIO_CONFIG;
  return ERROR_NONE;
}

enum error_code dp_apply_io_priority(
    const struct io_priority_settings *settings) {
  enum error_code error = dp_validate_io_priority(settings);
  int value;

  if (error || settings == NULL || !settings->configured)
    return error;
  value = (io_class_value(settings->class_name) << IOPRIO_CLASS_SHIFT) |
          settings->priority;
  if (syscall(SYS_ioprio_set, IOPRIO_WHO_PROCESS, 0, value) == -1)
    return dp_record_failure(ERROR_PROCESS_IOPRIO, "ioprio_set",
                             settings->class_name);
  return ERROR_NONE;
}

/** Check process.user.umask. Rejects anything above 0777 (non-permission bits). */
enum error_code dp_validate_umask(unsigned mask) {
  return mask <= UMASK_MAX ? ERROR_NONE : ERROR_PROCESS_UMASK_CONFIG;
}

enum error_code dp_set_umask(unsigned mask) {
  enum error_code error = dp_validate_umask(mask);

  if (error)
    return error;
  umask((mode_t)mask);
  return ERROR_NONE;
}
