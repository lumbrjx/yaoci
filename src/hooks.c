#include <json-c/json.h>
#include <string.h>

#include "hooks.h"
#include "yaoci/dp.h"

#define HOOK_DEFAULT_TIMEOUT_MS 30000U

enum error_code run_hook_list(const struct hook_list *list, const char *id,
                              const char *bundle, const char *status,
                              int64_t pid) {
  json_object *state;
  const char *text;
  enum error_code error = ERROR_NONE;
  size_t index;

  if (list == NULL || list->count == 0)
    return ERROR_NONE;
  /* The OCI state document is the hook's stdin. */
  state = json_object_new_object();
  if (state == NULL)
    return ERROR_MEMORY;
  json_object_object_add(state, "ociVersion", json_object_new_string("1.0.2"));
  json_object_object_add(state, "id",
                         json_object_new_string(id != NULL ? id : ""));
  json_object_object_add(state, "status", json_object_new_string(status));
  json_object_object_add(state, "pid", json_object_new_int64(pid));
  json_object_object_add(state, "bundle",
                         json_object_new_string(bundle != NULL ? bundle : ""));
  text = json_object_to_json_string_ext(state, JSON_C_TO_STRING_PLAIN | JSON_C_TO_STRING_NOSLASHESCAPE);
  if (text == NULL)
    error = ERROR_OUTPUT;
  for (index = 0; !error && index < list->count; index++)
    error = dp_run_hook(&list->hooks[index], text, strlen(text));
  json_object_put(state);
  return error;
}

unsigned hook_list_budget_ms(const struct hook_list *list) {
  unsigned total = 0;
  size_t index;

  for (index = 0; index < list->count; index++)
    total += list->hooks[index].timeout != 0
                 ? list->hooks[index].timeout * 1000U
                 : HOOK_DEFAULT_TIMEOUT_MS;
  return total;
}

bool hooks_need_handoff(const struct hooks_settings *hooks) {
  return hooks->stages[HOOK_PRESTART].count != 0 ||
         hooks->stages[HOOK_CREATE_RUNTIME].count != 0 ||
         hooks->stages[HOOK_CREATE_CONTAINER].count != 0 ||
         hooks->stages[HOOK_START_CONTAINER].count != 0;
}
