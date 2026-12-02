#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "yaoci/dp.h"

/** Locate a numbered field after the process name in a proc stat record. */
static char *find_stat_field(char *record, int target) {
  char *field = strrchr(record, ')');
  int index;

  if (field == NULL || field[1] != ' ')
    return NULL;
  field += 2;
  for (index = 3; index < target; index++) {
    field = strchr(field, ' ');
    if (field == NULL)
      return NULL;
    while (*field == ' ')
      field++;
  }
  return field;
}

/** Read one complete proc stat record and close its stream. */
static enum error_code read_stat(pid_t process, char *record, size_t size) {
  char path[64];
  FILE *stream;
  enum error_code error = ERROR_NONE;

  if (snprintf(path, sizeof(path), "/proc/%ld/stat", (long)process) < 0)
    return ERROR_PROCESS_INSPECT;
  stream = fopen(path, "r");
  if (stream == NULL)
    return errno == ENOENT ? ERROR_PROCESS_NOT_FOUND : ERROR_PROCESS_INSPECT;
  if (fgets(record, size, stream) == NULL)
    error = ERROR_PROCESS_INSPECT;
  if (fclose(stream) != 0)
    error = ERROR_PROCESS_INSPECT;
  return error;
}

struct dp_process_info dp_inspect_process(pid_t process) {
  struct dp_process_info result = {0};
  char record[4096];
  char *state;
  char *started_at;
  char *end;

  if (process <= 0) {
    result.error = ERROR_INVALID_ARGUMENT;
    return result;
  }
  result.error = read_stat(process, record, sizeof(record));
  if (result.error)
    return result;
  state = find_stat_field(record, 3);
  started_at = find_stat_field(record, 22);
  if (state == NULL || started_at == NULL) {
    result.error = ERROR_PROCESS_INSPECT;
    return result;
  }
  result.zombie = *state == 'Z';
  errno = 0;
  result.started_at = strtoull(started_at, &end, 10);
  if (errno != 0 || *end != ' ')
    result.error = ERROR_PROCESS_INSPECT;
  return result;
}

enum error_code
dp_process_owns_pid_namespace(const struct dp_process_handle *handle,
                              bool *owns) {
  char path[64];
  char line[256];
  FILE *stream;
  enum error_code error = ERROR_PROCESS_INSPECT;

  if (handle == NULL || owns == NULL || handle->descriptor < 0)
    return ERROR_INVALID_ARGUMENT;
  *owns = false;
  /* A pidfd's fdinfo lists the pid in every namespace, outermost first. */
  if (snprintf(path, sizeof(path), "/proc/self/fdinfo/%d",
               handle->descriptor) < 0)
    return ERROR_PROCESS_INSPECT;
  stream = fopen(path, "r");
  if (stream == NULL)
    return ERROR_PROCESS_INSPECT;
  while (fgets(line, sizeof(line), stream) != NULL) {
    char *last;

    if (strncmp(line, "NSpid:", 6) != 0)
      continue;
    last = strrchr(line, '\t');
    /* Init of a nested namespace ends in 1 and has more than one entry. */
    *owns = last != NULL && last > strchr(line, '\t') && atol(last + 1) == 1;
    error = ERROR_NONE;
    break;
  }
  if (fclose(stream) != 0)
    error = ERROR_PROCESS_INSPECT;
  return error;
}
