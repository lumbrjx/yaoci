#ifndef YAOCI_OCI_CONFIG_H
#define YAOCI_OCI_CONFIG_H

#include <ocispec/runtime_spec_schema_config_schema.h>

#include "yaoci/errors.h"

typedef runtime_spec_schema_config_schema oci_config;

/**
 * Load config.json from an OCI bundle directory.
 *
 * On success, config receives a parsed document released by free_oci_config.
 */
enum error_code load_oci_config(const char *bundle, oci_config **config);

/**
 * Check the minimum requirements yaoci needs before creating a Linux
 * container.
 */
enum error_code validate_oci_config(const oci_config *config);

/** Release the parsed document held by config. */
void free_oci_config(oci_config *config);

/** Return the borrowed OCI version string. */
const char *oci_version(const oci_config *config);

/** Return the borrowed root filesystem path. */
const char *oci_rootfs(const oci_config *config);

/** Return the validated process argument vector owned by config. */
char *const *oci_args(const oci_config *config);

/** Serialize config to an allocated JSON string. */
enum error_code make_oci_json(const oci_config *config, char **json);

/** Release JSON returned by make_oci_json. */
void free_oci_json(char *json);

#endif /* YAOCI_OCI_CONFIG_H */
