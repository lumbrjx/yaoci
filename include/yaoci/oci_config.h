#ifndef YAOCI_OCI_CONFIG_H
#define YAOCI_OCI_CONFIG_H

#include <ocispec/runtime_spec_schema_config_schema.h>

#include "yaoci/errors.h"

/* An owned OCI runtime configuration parsed by libocispec. */
typedef runtime_spec_schema_config_schema oci_config;

/*
 * Load config.json from an OCI bundle directory.
 *
 * On success, returns 0 and stores an owned configuration in config. On
 * failure, returns -1 and stores an error code when error is non-NULL.
 */
int oci_config_load_bundle(const char *bundle, oci_config **config,
                           enum error_code *error);

/*
 * Check the minimum requirements yaoci needs before creating a Linux
 * container. On failure, stores an error code when error is non-NULL.
 */
int oci_config_validate_linux(const oci_config *config, enum error_code *error);

void oci_config_free(oci_config *config);

/* Borrowed strings that remain valid until config is freed. */
const char *oci_config_version(const oci_config *config);
const char *oci_config_rootfs(const oci_config *config);

#endif /* YAOCI_OCI_CONFIG_H */
