#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "logging.h"
#include "yaoci/dp.h"

#define RUNTIME_LOG_RECORD_SIZE 1024

enum runtime_log_format {
  RUNTIME_LOG_TEXT,
  RUNTIME_LOG_JSON,
};

struct runtime_log_record {
  char data[RUNTIME_LOG_RECORD_SIZE];
  size_t length;
};

static const char *debug_capture_path;
static const char *runtime_log_path;
static enum runtime_log_format runtime_log_format = RUNTIME_LOG_TEXT;

/** Describe one complete borrowed string for data-plane output. */
static struct dp_text text(const char *value) {
  return (struct dp_text){value, strlen(value)};
}

/** Select a supported runtime log format. */
static enum error_code parse_log_format(const char *name,
                                        enum runtime_log_format *format) {
  if (name == NULL || name[0] == '\0' || strcmp(name, "text") == 0) {
    *format = RUNTIME_LOG_TEXT;
    return ERROR_NONE;
  }
  if (strcmp(name, "json") == 0) {
    *format = RUNTIME_LOG_JSON;
    return ERROR_NONE;
  }
  return ERROR_LOG_FORMAT;
}

/** Append bytes to a bounded runtime log record. */
static bool append_bytes(struct runtime_log_record *record, const char *value,
                         size_t length) {
  if (length > sizeof(record->data) - record->length)
    return false;
  memcpy(record->data + record->length, value, length);
  record->length += length;
  return true;
}

/** Append one complete string to a bounded runtime log record. */
static bool append_string(struct runtime_log_record *record,
                          const char *value) {
  return append_bytes(record, value, strlen(value));
}

/** Append one JSON-safe string value without allocating memory. */
static bool append_json_text(struct runtime_log_record *record,
                             const char *value) {
  static const char hexadecimal[] = "0123456789abcdef";

  while (*value != '\0') {
    unsigned char byte = (unsigned char)*value++;
    char character = (char)byte;
    char escaped[6];

    if (byte == '"' || byte == '\\') {
      escaped[0] = '\\';
      escaped[1] = (char)byte;
      if (!append_bytes(record, escaped, 2))
        return false;
    } else if (byte == '\n' || byte == '\r' || byte == '\t') {
      escaped[0] = '\\';
      if (byte == '\n')
        escaped[1] = 'n';
      else if (byte == '\r')
        escaped[1] = 'r';
      else
        escaped[1] = 't';
      if (!append_bytes(record, escaped, 2))
        return false;
    } else if (byte < 0x20) {
      escaped[0] = '\\';
      escaped[1] = 'u';
      escaped[2] = '0';
      escaped[3] = '0';
      escaped[4] = hexadecimal[byte >> 4];
      escaped[5] = hexadecimal[byte & 0x0f];
      if (!append_bytes(record, escaped, sizeof(escaped)))
        return false;
    } else if (!append_bytes(record, &character, 1)) {
      return false;
    }
  }
  return true;
}

/** Append diagnostic text with escaping only when JSON requires it. */
static bool append_log_text(struct runtime_log_record *record,
                            const char *value, bool json) {
  if (json)
    return append_json_text(record, value);
  return append_string(record, value);
}

/** Add the common yaoci diagnostic text to a runtime log record. */
static bool append_diagnostic(struct runtime_log_record *record,
                              const char *command, const char *message,
                              bool json) {
  if (!append_log_text(record, "yaoci: ", json))
    return false;
  if (command != NULL) {
    if (!append_log_text(record, command, json) ||
        !append_log_text(record, ": ", json))
      return false;
  }
  return append_log_text(record, message, json);
}

/** Build one text or runc-compatible JSON error record. */
static enum error_code make_error_record(struct runtime_log_record *record,
                                         const char *command,
                                         const char *message) {
  bool json = runtime_log_format == RUNTIME_LOG_JSON;

  record->length = 0;
  if (json && !append_string(record, "{\"level\":\"error\",\"msg\":\""))
    return ERROR_OUTPUT;
  if (!append_diagnostic(record, command, message, json))
    return ERROR_OUTPUT;
  if (!append_string(record, json ? "\"}\n" : "\n"))
    return ERROR_OUTPUT;
  return ERROR_NONE;
}

/** Deliver one complete record to the selected log destination. */
static enum error_code deliver_record(const struct runtime_log_record *record) {
  struct dp_text output = {record->data, record->length};

  if (runtime_log_path != NULL)
    return dp_append_text(runtime_log_path, &output, 1);
  return dp_write_text(DP_OUTPUT_ERROR, &output, 1);
}

/** Validate and retain runtime logging options for later diagnostics. */
enum error_code configure_runtime_log(const char *path, const char *format) {
  enum runtime_log_format selected;
  enum error_code error;

  error = parse_log_format(format, &selected);
  if (error)
    return error;
  if (path != NULL && path[0] != '\0' && dp_append_text(path, NULL, 0))
    return ERROR_LOG_CONFIGURE;
  runtime_log_path = path != NULL && path[0] != '\0' ? path : NULL;
  runtime_log_format = selected;
  return ERROR_NONE;
}

/** Format and deliver one command-aware runtime diagnostic. */
enum error_code log_runtime_error(const char *command, const char *message) {
  struct runtime_log_record record;
  enum error_code error;

  if (message == NULL)
    return ERROR_INVALID_ARGUMENT;
  error = make_error_record(&record, command, message);
  if (error)
    return error;
  return deliver_record(&record);
}

/** Append one indexed invocation argument without allocating memory. */
static enum error_code append_argument(const char *path, int index,
                                       const char *argument) {
  char number[32];
  struct dp_text record[5];
  int length;

  if (argument == NULL)
    return ERROR_CONFIG_CAPTURE;
  length = snprintf(number, sizeof(number), "%d", index);
  if (length < 0 || (size_t)length >= sizeof(number))
    return ERROR_CONFIG_CAPTURE;
  record[0] = text("  argv[");
  record[1] = (struct dp_text){number, (size_t)length};
  record[2] = text("]: ");
  record[3] = text(argument);
  record[4] = text("\n");
  return dp_append_text(path, record, sizeof(record) / sizeof(record[0]));
}

/** Validate invocation arguments before creating a partial capture record. */
static bool valid_arguments(int argc, char *argv[]) {
  int index;

  if (argc < 0 || (argc != 0 && argv == NULL))
    return false;
  for (index = 0; index < argc; index++) {
    if (argv[index] == NULL)
      return false;
  }
  return true;
}

/** Record the invocation and retain the configured capture path. */
enum error_code configure_debug_capture(const char *path, int argc,
                                        char *argv[]) {
  struct dp_text heading = text("yaoci invocation:\n");
  enum error_code error;
  int index;

  /* No path means no capture; this also drops a path that is going away. */
  if (path == NULL || path[0] == '\0') {
    debug_capture_path = NULL;
    return ERROR_NONE;
  }
  if (!valid_arguments(argc, argv))
    return ERROR_INVALID_ARGUMENT;
  error = dp_append_text(path, &heading, 1);
  for (index = 0; !error && index < argc; index++)
    error = append_argument(path, index, argv[index]);
  if (error)
    return ERROR_DEBUG_CAPTURE;
  debug_capture_path = path;
  return ERROR_NONE;
}

enum error_code capture_config(const oci_config *config) {
  enum error_code error;
  char *json;
  struct dp_text record[3];

  if (debug_capture_path == NULL)
    return ERROR_NONE;
  error = make_config_json(config, &json);
  if (error)
    return error;
  record[0] = text("OCI configuration:\n");
  record[1] = text(json);
  record[2] = text("\n");
  error = dp_append_text(debug_capture_path, record, 3);
  free_config_json(json);
  return error ? ERROR_CONFIG_CAPTURE : ERROR_NONE;
}
