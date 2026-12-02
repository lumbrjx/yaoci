#ifndef YAOCI_OCI_CONFIG_H
#define YAOCI_OCI_CONFIG_H

#include <linux/limits.h>

#include <ocispec/runtime_spec_schema_config_schema.h>

#include "yaoci/errors.h"
#include "yaoci/process.h"

typedef runtime_spec_schema_config_schema oci_config;

/**
 * Load config.json from an OCI bundle directory.
 *
 * On success, config receives a parsed document released by free_config.
 */
enum error_code load_config(const char *bundle, oci_config **config);

/**
 * Check the minimum requirements yaoci needs before creating a Linux
 * container.
 */
enum error_code validate_config(const oci_config *config);

/** Release the parsed document held by config. */
void free_config(oci_config *config);

/** Return the borrowed OCI version string. */
const char *config_version(const oci_config *config);

/** Return the borrowed root filesystem path. */
const char *config_rootfs(const oci_config *config);

/** Resolve and validate the configured root filesystem path. */
enum error_code resolve_rootfs(const char *bundle, const oci_config *config,
                               char path[PATH_MAX]);

/** Return the normalized, borrowed lifecycle hooks (valid after validate). */
struct hooks_settings config_hooks(const oci_config *config);

/** Return borrowed settings for the configured process. */
struct process_settings config_process(const oci_config *config);

/** Validate cgroupsPath according to the selected cgroup manager. */
enum error_code validate_cgroup_config(const oci_config *config,
                                       enum cgroup_manager manager);

/** Return the normalized borrowed cgroup request. */
struct cgroup_settings config_cgroup(const oci_config *config,
                                     enum cgroup_manager manager);

/** Serialize config to an allocated JSON string. */
enum error_code make_config_json(const oci_config *config, char **json);

/** Release JSON returned by make_config_json. */
void free_config_json(char *json);

#endif /* YAOCI_OCI_CONFIG_H */
