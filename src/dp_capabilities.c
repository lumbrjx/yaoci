#include <errno.h>
#include <linux/capability.h>
#include <stdint.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "yaoci/dp.h"
#include "yaoci/process.h"

/** Names indexed by the Linux capability number, without heap allocation. */
static const char *const capability_names[] = {
    "CAP_CHOWN",              "CAP_DAC_OVERRIDE",
    "CAP_DAC_READ_SEARCH",    "CAP_FOWNER",
    "CAP_FSETID",             "CAP_KILL",
    "CAP_SETGID",             "CAP_SETUID",
    "CAP_SETPCAP",            "CAP_LINUX_IMMUTABLE",
    "CAP_NET_BIND_SERVICE",   "CAP_NET_BROADCAST",
    "CAP_NET_ADMIN",          "CAP_NET_RAW",
    "CAP_IPC_LOCK",           "CAP_IPC_OWNER",
    "CAP_SYS_MODULE",         "CAP_SYS_RAWIO",
    "CAP_SYS_CHROOT",         "CAP_SYS_PTRACE",
    "CAP_SYS_PACCT",          "CAP_SYS_ADMIN",
    "CAP_SYS_BOOT",           "CAP_SYS_NICE",
    "CAP_SYS_RESOURCE",       "CAP_SYS_TIME",
    "CAP_SYS_TTY_CONFIG",     "CAP_MKNOD",
    "CAP_LEASE",              "CAP_AUDIT_WRITE",
    "CAP_AUDIT_CONTROL",      "CAP_SETFCAP",
    "CAP_MAC_OVERRIDE",       "CAP_MAC_ADMIN",
    "CAP_SYSLOG",             "CAP_WAKE_ALARM",
    "CAP_BLOCK_SUSPEND",      "CAP_AUDIT_READ",
    "CAP_PERFMON",            "CAP_BPF",
    "CAP_CHECKPOINT_RESTORE",
};

_Static_assert(sizeof(capability_names) / sizeof(capability_names[0]) ==
                   CAP_LAST_CAP + 1,
               "update capability_names for the Linux headers");

struct capability_masks {
  uint64_t bounding;
  uint64_t permitted;
  uint64_t effective;
  uint64_t inheritable;
  uint64_t ambient;
};

/** Convert a named capability list to one bitset, rejecting duplicates. */
static enum error_code parse_list(struct capability_list list, uint64_t *mask) {
  size_t index;

  *mask = 0;
  if (list.count != 0 && list.names == NULL)
    return ERROR_PROCESS_CAPABILITIES_CONFIG;
  for (index = 0; index < list.count; index++) {
    size_t number;

    if (list.names[index] == NULL)
      return ERROR_PROCESS_CAPABILITIES_CONFIG;
    for (number = 0;
         number < sizeof(capability_names) / sizeof(capability_names[0]);
         number++) {
      if (strcmp(list.names[index], capability_names[number]) == 0)
        break;
    }
    if (number == sizeof(capability_names) / sizeof(capability_names[0]) ||
        (*mask & (UINT64_C(1) << number)) != 0)
      return ERROR_PROCESS_CAPABILITIES_CONFIG;
    *mask |= UINT64_C(1) << number;
  }
  return ERROR_NONE;
}

/** Parse all five sets and enforce relationships required by the kernel. */
static enum error_code parse_capabilities(
    const struct process_capabilities *source, struct capability_masks *masks) {
  if (source == NULL || masks == NULL)
    return ERROR_PROCESS_CAPABILITIES_CONFIG;
  *masks = (struct capability_masks){0};
  if (!source->configured)
    return source->bounding.count || source->permitted.count ||
                   source->effective.count || source->inheritable.count ||
                   source->ambient.count
               ? ERROR_PROCESS_CAPABILITIES_CONFIG
               : ERROR_NONE;
  if (parse_list(source->bounding, &masks->bounding) ||
      parse_list(source->permitted, &masks->permitted) ||
      parse_list(source->effective, &masks->effective) ||
      parse_list(source->inheritable, &masks->inheritable) ||
      parse_list(source->ambient, &masks->ambient))
    return ERROR_PROCESS_CAPABILITIES_CONFIG;
  if ((masks->effective & ~masks->permitted) != 0 ||
      (masks->ambient & ~(masks->permitted & masks->inheritable)) != 0)
    return ERROR_PROCESS_CAPABILITIES_CONFIG;
  return ERROR_NONE;
}

/**
 * Check process.capabilities before any set is changed.
 *
 * Accepts no capabilities section (all sets empty). Otherwise rejects when:
 *   - a name is NULL or not in capability_names
 *   - a name appears twice in the same set
 *   - effective holds a capability that permitted does not
 *   - ambient holds a capability not in both permitted and inheritable
 * The last two are kernel rules: capset and PR_CAP_AMBIENT_RAISE would
 * fail in the child with EPERM.
 */
enum error_code dp_validate_capabilities(
    const struct process_capabilities *capabilities) {
  struct capability_masks masks;

  return parse_capabilities(capabilities, &masks);
}

/** Keep exactly the requested capabilities in the child's bounding set. */
static enum error_code set_bounding(uint64_t requested) {
  unsigned number;

  for (number = 0; number < 64; number++) {
    int present = prctl(PR_CAPBSET_READ, number, 0, 0, 0);

    if (present == -1 && errno == EINVAL) {
      if ((requested >> number) != 0)
        return dp_record_failure(ERROR_PROCESS_CAPABILITIES,
                                 "PR_CAPBSET_READ", "unknown capability");
      return ERROR_NONE;
    }
    if (present == -1)
      return dp_record_failure(ERROR_PROCESS_CAPABILITIES, "prctl",
                               "PR_CAPBSET_READ");
    if (present == 0 && (requested & (UINT64_C(1) << number))) {
      /* A capability cannot be granted once the bounding set lost it. */
      errno = EPERM;
      return dp_record_failure(ERROR_PROCESS_CAPABILITIES, "bounding set",
                               "capability already dropped");
    }
    if (present != 0 && !(requested & (UINT64_C(1) << number)) &&
        prctl(PR_CAPBSET_DROP, number, 0, 0, 0) == -1)
      return dp_record_failure(ERROR_PROCESS_CAPABILITIES, "prctl",
                               "PR_CAPBSET_DROP");
  }
  if (prctl(PR_CAPBSET_READ, 64, 0, 0, 0) == -1 && errno == EINVAL)
    return ERROR_NONE;
  return dp_record_failure(ERROR_PROCESS_CAPABILITIES, "prctl",
                           "PR_CAPBSET_READ");
}

enum error_code dp_prepare_capabilities(
    const struct process_capabilities *capabilities) {
  struct capability_masks masks;
  enum error_code error = parse_capabilities(capabilities, &masks);

  if (error || !capabilities->configured)
    return error;
  error = set_bounding(masks.bounding);
  if (error)
    return error;
  if (prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) == -1)
    return dp_record_failure(ERROR_PROCESS_CAPABILITIES, "prctl",
                             "PR_SET_KEEPCAPS");
  return ERROR_NONE;
}

/** Install the permitted, effective, and inheritable kernel sets. */
static enum error_code set_current_sets(struct capability_masks masks) {
  struct __user_cap_header_struct header = {
      .version = _LINUX_CAPABILITY_VERSION_3, .pid = 0};
  struct __user_cap_data_struct data[2] = {0};

  data[0].permitted = (uint32_t)masks.permitted;
  data[1].permitted = (uint32_t)(masks.permitted >> 32);
  data[0].effective = (uint32_t)masks.effective;
  data[1].effective = (uint32_t)(masks.effective >> 32);
  data[0].inheritable = (uint32_t)masks.inheritable;
  data[1].inheritable = (uint32_t)(masks.inheritable >> 32);
  if (syscall(SYS_capset, &header, data) == -1)
    return dp_record_failure(ERROR_PROCESS_CAPABILITIES, "capset", NULL);
  return ERROR_NONE;
}

/** Raise requested ambient capabilities after installing their prerequisites. */
static enum error_code set_ambient(uint64_t requested) {
  unsigned number;

  for (number = 0; number < 64; number++) {
    if ((requested & (UINT64_C(1) << number)) != 0 &&
        prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, number, 0, 0) == -1)
      return dp_record_failure(ERROR_PROCESS_CAPABILITIES, "prctl",
                               "PR_CAP_AMBIENT_RAISE");
  }
  return ERROR_NONE;
}

enum error_code dp_set_capabilities(
    const struct process_capabilities *capabilities) {
  struct capability_masks masks;
  enum error_code error = parse_capabilities(capabilities, &masks);

  if (error || !capabilities->configured)
    return error;
  if (prctl(PR_SET_KEEPCAPS, 0, 0, 0, 0) == -1)
    return dp_record_failure(ERROR_PROCESS_CAPABILITIES, "prctl",
                             "PR_SET_KEEPCAPS");
  if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0) == -1)
    return dp_record_failure(ERROR_PROCESS_CAPABILITIES, "prctl",
                             "PR_CAP_AMBIENT_CLEAR_ALL");
  error = set_current_sets(masks);
  return error ? error : set_ambient(masks.ambient);
}
