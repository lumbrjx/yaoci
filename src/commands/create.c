#include <stdio.h>
#include <stdlib.h>

#include "yaoci/errors.h"
#include "yaoci/oci_config.h"

#include "commands/commands.h"

static void print_create_message(const char *message) {
  fprintf(stderr, "{\"level\":\"error\",\"msg\":\"yaoci: %s\"}\n", message);
}

static void capture_loaded_config(const char *json) {
  const char *path = getenv("YAOCI_DEBUG_LOG");
  FILE *stream;

  if (path == NULL) {
    return;
  }

  stream = fopen(path, "a");
  if (stream != NULL) {
    fprintf(stream, "OCI configuration:\n%s\n", json);
    fclose(stream);
  }
}

static void print_loaded_config(const oci_config *config) {
  char *generate_error = NULL;
  char *json = runtime_spec_schema_config_schema_generate_json(config, NULL,
                                                               &generate_error);

  if (json == NULL) {
    print_create_message("cannot serialize loaded config.json");
  } else {
    capture_loaded_config(json);
    fprintf(stderr,
            "{\"level\":\"error\",\"msg\":\"yaoci: observer-only "
            "create\",\"ociConfig\":%s}\n",
            json);
  }

  free(generate_error);
  free(json);
}

int create_command(const struct create_options *options) {
  enum error_code error;
  oci_config *config = NULL;
  int status = 125;

  if (oci_config_load_bundle(options->bundle, &config, &error) != 0) {
    print_create_message(error_message(error));
    status = 125;
  } else if (oci_config_validate_linux(config, &error) != 0) {
    print_loaded_config(config);
    print_create_message(error_message(error));
    status = 125;
  } else {
    print_loaded_config(config);
    print_create_message(
        "configuration parsed successfully; container creation is not "
        "implemented");
  }

  oci_config_free(config);
  return status;
}
