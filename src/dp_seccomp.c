#include <errno.h>
#include <seccomp.h>
#include <stdint.h>
#include <string.h>

#include "yaoci/dp.h"
#include "yaoci/process.h"

/** Translate an OCI architecture name into a libseccomp token. */
static uint32_t architecture(const char *name) {
  static const struct {
    const char *name;
    uint32_t token;
  } values[] = {
      {"SCMP_ARCH_X86", SCMP_ARCH_X86},
      {"SCMP_ARCH_X86_64", SCMP_ARCH_X86_64},
      {"SCMP_ARCH_X32", SCMP_ARCH_X32},
      {"SCMP_ARCH_ARM", SCMP_ARCH_ARM},
      {"SCMP_ARCH_AARCH64", SCMP_ARCH_AARCH64},
      {"SCMP_ARCH_MIPS", SCMP_ARCH_MIPS},
      {"SCMP_ARCH_MIPS64", SCMP_ARCH_MIPS64},
      {"SCMP_ARCH_MIPS64N32", SCMP_ARCH_MIPS64N32},
      {"SCMP_ARCH_MIPSEL", SCMP_ARCH_MIPSEL},
      {"SCMP_ARCH_MIPSEL64", SCMP_ARCH_MIPSEL64},
      {"SCMP_ARCH_MIPSEL64N32", SCMP_ARCH_MIPSEL64N32},
      {"SCMP_ARCH_PPC", SCMP_ARCH_PPC},
      {"SCMP_ARCH_PPC64", SCMP_ARCH_PPC64},
      {"SCMP_ARCH_PPC64LE", SCMP_ARCH_PPC64LE},
      {"SCMP_ARCH_S390", SCMP_ARCH_S390},
      {"SCMP_ARCH_S390X", SCMP_ARCH_S390X},
      {"SCMP_ARCH_PARISC", SCMP_ARCH_PARISC},
      {"SCMP_ARCH_PARISC64", SCMP_ARCH_PARISC64},
      {"SCMP_ARCH_RISCV64", SCMP_ARCH_RISCV64},
      {"SCMP_ARCH_LOONGARCH64", SCMP_ARCH_LOONGARCH64},
      {"SCMP_ARCH_M68K", SCMP_ARCH_M68K},
      {"SCMP_ARCH_SH", SCMP_ARCH_SH},
      {"SCMP_ARCH_SHEB", SCMP_ARCH_SHEB},
  };
  size_t index;

  if (name == NULL)
    return UINT32_MAX;
  for (index = 0; index < sizeof(values) / sizeof(values[0]); index++) {
    if (strcmp(name, values[index].name) == 0)
      return values[index].token;
  }
  return UINT32_MAX;
}

/** Return whether an action carries the configured 16-bit result value. */
static bool action_uses_errno(const char *name) {
  return name != NULL &&
         (strcmp(name, "SCMP_ACT_ERRNO") == 0 ||
          strcmp(name, "SCMP_ACT_TRACE") == 0);
}

/** Translate an OCI action and its optional result value. */
static uint32_t action(const char *name, uint32_t value, bool present) {
  uint32_t result = present ? value : EPERM;

  if (name == NULL || result > UINT16_MAX)
    return UINT32_MAX;
  if (strcmp(name, "SCMP_ACT_KILL") == 0 ||
      strcmp(name, "SCMP_ACT_KILL_THREAD") == 0)
    return present ? UINT32_MAX : SCMP_ACT_KILL_THREAD;
  if (strcmp(name, "SCMP_ACT_KILL_PROCESS") == 0)
    return present ? UINT32_MAX : SCMP_ACT_KILL_PROCESS;
  if (strcmp(name, "SCMP_ACT_TRAP") == 0)
    return present ? UINT32_MAX : SCMP_ACT_TRAP;
  if (strcmp(name, "SCMP_ACT_ERRNO") == 0)
    return SCMP_ACT_ERRNO(result);
  if (strcmp(name, "SCMP_ACT_TRACE") == 0)
    return SCMP_ACT_TRACE(result);
  if (strcmp(name, "SCMP_ACT_ALLOW") == 0)
    return present ? UINT32_MAX : SCMP_ACT_ALLOW;
  if (strcmp(name, "SCMP_ACT_LOG") == 0)
    return present ? UINT32_MAX : SCMP_ACT_LOG;
  return UINT32_MAX;
}

/** Translate one syscall-argument comparison. */
static enum scmp_compare comparison(const char *name) {
  if (name == NULL)
    return _SCMP_CMP_MAX;
  if (strcmp(name, "SCMP_CMP_NE") == 0)
    return SCMP_CMP_NE;
  if (strcmp(name, "SCMP_CMP_LT") == 0)
    return SCMP_CMP_LT;
  if (strcmp(name, "SCMP_CMP_LE") == 0)
    return SCMP_CMP_LE;
  if (strcmp(name, "SCMP_CMP_EQ") == 0)
    return SCMP_CMP_EQ;
  if (strcmp(name, "SCMP_CMP_GE") == 0)
    return SCMP_CMP_GE;
  if (strcmp(name, "SCMP_CMP_GT") == 0)
    return SCMP_CMP_GT;
  if (strcmp(name, "SCMP_CMP_MASKED_EQ") == 0)
    return SCMP_CMP_MASKED_EQ;
  return _SCMP_CMP_MAX;
}

/** Validate the optional architecture list and reject duplicates. */
static enum error_code
validate_architectures(const struct seccomp_settings *settings) {
  size_t index;

  if (settings->architecture_count != 0 && settings->architectures == NULL)
    return ERROR_SECCOMP_CONFIG;
  for (index = 0; index < settings->architecture_count; index++) {
    size_t previous;

    if (architecture(settings->architectures[index]) == UINT32_MAX)
      return ERROR_SECCOMP_CONFIG;
    for (previous = 0; previous < index; previous++) {
      if (strcmp(settings->architectures[index],
                 settings->architectures[previous]) == 0)
        return ERROR_SECCOMP_CONFIG;
    }
  }
  return ERROR_NONE;
}

/** Return whether a filter flag has an implemented libseccomp mapping. */
static bool valid_flag(const char *flag) {
  return flag != NULL &&
         (strcmp(flag, "SECCOMP_FILTER_FLAG_TSYNC") == 0 ||
          strcmp(flag, "SECCOMP_FILTER_FLAG_LOG") == 0 ||
          strcmp(flag, "SECCOMP_FILTER_FLAG_SPEC_ALLOW") == 0 ||
          strcmp(flag, "SECCOMP_FILTER_FLAG_WAIT_KILLABLE_RECV") == 0);
}

/** Validate the optional filter flags and reject duplicates. */
static enum error_code validate_flags(const struct seccomp_settings *settings) {
  size_t index;

  if (settings->flag_count != 0 && settings->flags == NULL)
    return ERROR_SECCOMP_CONFIG;
  for (index = 0; index < settings->flag_count; index++) {
    const char *flag = settings->flags[index];
    size_t previous;

    if (!valid_flag(flag))
      return ERROR_SECCOMP_CONFIG;
    for (previous = 0; previous < index; previous++) {
      if (strcmp(flag, settings->flags[previous]) == 0)
        return ERROR_SECCOMP_CONFIG;
    }
  }
  return ERROR_NONE;
}

/** Validate one syscall-argument comparison. */
static enum error_code
validate_argument(const struct seccomp_argument *argument) {
  if (!argument->index_present || !argument->value_present ||
      argument->index >= 6 || comparison(argument->operation) == _SCMP_CMP_MAX)
    return ERROR_SECCOMP_CONFIG;
  return ERROR_NONE;
}

/** Validate one rule without making a kernel call. */
static enum error_code validate_rule(const struct seccomp_rule *rule) {
  size_t index;

  if (rule->name_count == 0 || rule->names == NULL || rule->action == NULL ||
      strcmp(rule->action, "SCMP_ACT_NOTIFY") == 0 ||
      action(rule->action, rule->errno_value, rule->errno_present) ==
          UINT32_MAX ||
      (rule->errno_present && !action_uses_errno(rule->action)) ||
      rule->argument_count > PROCESS_SECCOMP_ARGUMENT_MAX)
    return ERROR_SECCOMP_CONFIG;
  for (index = 0; index < rule->name_count; index++) {
    if (rule->names[index] == NULL ||
        seccomp_syscall_resolve_name(rule->names[index]) == __NR_SCMP_ERROR)
      return ERROR_SECCOMP_CONFIG;
  }
  for (index = 0; index < rule->argument_count; index++) {
    if (validate_argument(&rule->arguments[index]))
      return ERROR_SECCOMP_CONFIG;
  }
  return ERROR_NONE;
}

/** Validate every rule in a bounded profile. */
static enum error_code validate_rules(const struct seccomp_settings *settings) {
  size_t index;

  if (settings->rule_count > PROCESS_SECCOMP_RULE_MAX)
    return ERROR_SECCOMP_CONFIG;
  for (index = 0; index < settings->rule_count; index++) {
    if (validate_rule(&settings->rules[index]))
      return ERROR_SECCOMP_CONFIG;
  }
  return ERROR_NONE;
}

/**
 * Check linux.seccomp before any filter is built.
 *
 * Accepts no seccomp section. Otherwise rejects when:
 *   - the profile was too large to copy (`oversized`)
 *   - defaultAction is missing, unknown, or SCMP_ACT_NOTIFY
 *   - listenerPath or listenerMetadata is set (notification unsupported)
 *   - an architecture or flag is unknown, or listed twice
 *   - there are more than PROCESS_SECCOMP_RULE_MAX (128) rules
 *   - a rule has no syscall names, an unknown syscall name, an unknown or
 *     NOTIFY action, an errnoRet on an action that takes none, or more than
 *     6 argument checks
 *   - an argument check lacks index or value, has index >= 6, or an
 *     unknown operator
 * Nothing here calls the kernel; it only checks names and shapes.
 */
enum error_code dp_validate_seccomp(const struct seccomp_settings *settings) {
  if (settings == NULL)
    return ERROR_SECCOMP_CONFIG;
  if (!settings->configured)
    return ERROR_NONE;
  if (settings->oversized || settings->default_action == NULL ||
      action(settings->default_action, settings->default_errno,
             settings->default_errno_present) == UINT32_MAX ||
      strcmp(settings->default_action, "SCMP_ACT_NOTIFY") == 0 ||
      settings->listener_path != NULL || settings->listener_metadata != NULL)
    return ERROR_SECCOMP_CONFIG;
  if (validate_architectures(settings) || validate_flags(settings) ||
      validate_rules(settings))
    return ERROR_SECCOMP_CONFIG;
  return ERROR_NONE;
}

/** Note a libseccomp failure; it returns -errno instead of setting errno. */
static enum error_code seccomp_failure(int result, const char *operation,
                                       const char *subject) {
  errno = result < 0 ? -result : EINVAL;
  return dp_record_failure(ERROR_SECCOMP_APPLY, operation, subject);
}

/** Add the explicitly configured architectures to a filter context. */
static enum error_code add_architectures(scmp_filter_ctx filter,
                                         const struct seccomp_settings *settings) {
  uint32_t native = seccomp_arch_native();
  bool keep_native = false;
  size_t index;

  for (index = 0; index < settings->architecture_count; index++) {
    uint32_t token = architecture(settings->architectures[index]);
    int result;

    if (token == native) {
      keep_native = true;
      continue;
    }
    result = seccomp_arch_add(filter, token);
    if (result != 0 && result != -EEXIST)
      return seccomp_failure(result, "seccomp_arch_add",
                             settings->architectures[index]);
  }
  if (settings->architecture_count != 0 && !keep_native) {
    int result = seccomp_arch_remove(filter, native);

    if (result != 0)
      return seccomp_failure(result, "seccomp_arch_remove", NULL);
  }
  return ERROR_NONE;
}

/** Apply filter flags supported by the non-notification path. */
static enum error_code apply_flags(scmp_filter_ctx filter,
                                   const struct seccomp_settings *settings) {
  size_t index;

  for (index = 0; index < settings->flag_count; index++) {
    const char *flag = settings->flags[index];
    enum scmp_filter_attr attribute;
    int result;

    if (strcmp(flag, "SECCOMP_FILTER_FLAG_TSYNC") == 0)
      attribute = SCMP_FLTATR_CTL_TSYNC;
    else if (strcmp(flag, "SECCOMP_FILTER_FLAG_LOG") == 0)
      attribute = SCMP_FLTATR_CTL_LOG;
    else if (strcmp(flag, "SECCOMP_FILTER_FLAG_SPEC_ALLOW") == 0)
      attribute = SCMP_FLTATR_CTL_SSB;
    else
      attribute = SCMP_FLTATR_CTL_WAITKILL;
    result = seccomp_attr_set(filter, attribute, 1);
    if (result != 0)
      return seccomp_failure(result, "seccomp_attr_set", flag);
  }
  return ERROR_NONE;
}

/** Add every syscall name covered by one rule. */
static enum error_code add_rule(scmp_filter_ctx filter,
                                const struct seccomp_rule *rule) {
  struct scmp_arg_cmp arguments[PROCESS_SECCOMP_ARGUMENT_MAX];
  uint32_t rule_action =
      action(rule->action, rule->errno_value, rule->errno_present);
  size_t index;

  for (index = 0; index < rule->argument_count; index++) {
    arguments[index] =
        (struct scmp_arg_cmp){rule->arguments[index].index,
                              comparison(rule->arguments[index].operation),
                              rule->arguments[index].value,
                              rule->arguments[index].value_two};
  }
  for (index = 0; index < rule->name_count; index++) {
    int syscall_number = seccomp_syscall_resolve_name(rule->names[index]);
    int result = seccomp_rule_add_array(filter, rule_action, syscall_number,
                                        (unsigned)rule->argument_count,
                                        arguments);

    if (result != 0)
      return seccomp_failure(result, "seccomp_rule_add", rule->names[index]);
  }
  return ERROR_NONE;
}

/** Build and load the validated syscall filter for the current process. */
enum error_code dp_apply_seccomp(const struct seccomp_settings *settings) {
  scmp_filter_ctx filter;
  enum error_code error;
  size_t index;

  error = dp_validate_seccomp(settings);
  if (error || !settings->configured)
    return error;
  filter = seccomp_init(action(settings->default_action,
                               settings->default_errno,
                               settings->default_errno_present));
  if (filter == NULL)
    return seccomp_failure(-ENOMEM, "seccomp_init", NULL);
  error = add_architectures(filter, settings);
  if (!error)
    error = apply_flags(filter, settings);
  for (index = 0; !error && index < settings->rule_count; index++)
    error = add_rule(filter, &settings->rules[index]);
  if (!error) {
    int result = seccomp_load(filter);

    if (result != 0)
      error = seccomp_failure(result, "seccomp_load", NULL);
  }
  seccomp_release(filter);
  return error;
}
