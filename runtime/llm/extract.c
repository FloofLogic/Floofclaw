#include "extract.h"

#include "kind.h"
#include "llm.h"
#include "request.h"
#include "../support/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void llm_tool_calls_free(LlmToolCallList *list) {
  if (!list) return;
  for (size_t i = 0; i < list->count && i < LLM_MAX_TOOL_CALLS; ++i) {
    free(list->calls[i].args);
    list->calls[i].args = NULL;
    list->calls[i].args_len = 0U;
    list->calls[i].args_cap = 0U;
  }
  memset(list, 0, sizeof(*list));
}

const LlmToolCall *llm_tool_calls_find_index(const LlmToolCallList *list,
                                             int index) {
  if (!list) return NULL;
  for (size_t i = 0; i < list->count && i < LLM_MAX_TOOL_CALLS; ++i) {
    if (list->calls[i].index == index) return &list->calls[i];
  }
  return NULL;
}

int llm_tool_calls_add(LlmToolCallList *list, int index,
                       const char *name, const char *args_fragment) {
  LlmToolCall *slot = NULL;
  size_t frag_len = args_fragment ? strlen(args_fragment) : 0U;
  if (!list) return -1;
  for (size_t i = 0; i < list->count; ++i) {
    if (list->calls[i].index == index) {
      slot = &list->calls[i];
      break;
    }
  }
  if (!slot) {
    if (list->count >= LLM_MAX_TOOL_CALLS) return -1;
    slot = &list->calls[list->count++];
    memset(slot, 0, sizeof(*slot));
    slot->index = index;
  }
  if (name && name[0] && !slot->name[0])
    snprintf(slot->name, sizeof(slot->name), "%s", name);
  if (frag_len > 0U) {
    if (frag_len > (size_t)LLM_RESP_MAX ||
        list->total_args_bytes > (size_t)LLM_RESP_MAX - frag_len)
      return -1;
    if (slot->args_len + frag_len + 1U > slot->args_cap) {
      size_t new_cap = slot->args_cap ? slot->args_cap * 2U : 256U;
      char *grown;
      while (new_cap < slot->args_len + frag_len + 1U) new_cap *= 2U;
      grown = (char *)realloc(slot->args, new_cap);
      if (!grown) return -1;
      slot->args = grown;
      slot->args_cap = new_cap;
    }
    memcpy(slot->args + slot->args_len, args_fragment, frag_len);
    slot->args_len += frag_len;
    slot->args[slot->args_len] = '\0';
    list->total_args_bytes += frag_len;
  }
  return 0;
}

static int append_slice(char *out, size_t out_len, size_t *pos,
                        const char *s, size_t n) {
  if (!out || !pos || !s || *pos + n >= out_len) return -1;
  if (n > 0U) memcpy(out + *pos, s, n);
  *pos += n;
  out[*pos] = '\0';
  return 0;
}

static int append_str(char *out, size_t out_len, size_t *pos, const char *s) {
  return append_slice(out, out_len, pos, s ? s : "", strlen(s ? s : ""));
}

static int is_blank_str(const char *s) {
  if (!s) return 1;
  while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
  return *s == '\0';
}

int llm_tool_calls_to_json(const LlmToolCallList *list,
                           char *out, size_t out_len) {
  size_t pos = 0U;
  if (!list || list->count == 0U || !out || out_len == 0U) return -1;
  out[0] = '\0';
  if (append_str(out, out_len, &pos, "{\"calls\":[") != 0) return -1;
  for (size_t i = 0; i < list->count; ++i) {
    const LlmToolCall *c = &list->calls[i];
    const char *canonical = llm_tool_name_from_wire(c->name);
    char ename[LLM_NAME_MAX * 2];
    char *compact_args = NULL;
    if (!canonical[0] || json_escape(canonical, ename, sizeof(ename)) != 0)
      return -1;
    if (is_blank_str(c->args)) {
      compact_args = strdup("{}");
    } else {
      JsonRef args_ref;
      if (json_ref_top_object(c->args, &args_ref) != 0) return -1;
      compact_args = json_ref_value_compact_dup(&args_ref);
    }
    if (!compact_args) return -1;
    if ((i > 0U && append_str(out, out_len, &pos, ",") != 0) ||
        append_str(out, out_len, &pos, "{\"name\":\"") != 0 ||
        append_str(out, out_len, &pos, ename) != 0 ||
        append_str(out, out_len, &pos, "\",\"args\":") != 0 ||
        append_str(out, out_len, &pos, compact_args) != 0 ||
        append_str(out, out_len, &pos, "}") != 0) {
      free(compact_args);
      return LLM_ERR_MODEL_OUTPUT_TOO_LARGE;
    }
    free(compact_args);
  }
  if (append_str(out, out_len, &pos, "]}") != 0)
    return LLM_ERR_MODEL_OUTPUT_TOO_LARGE;
  return 0;
}

int llm_plain_text_to_message_call(const char *text,
                                   char *out, size_t out_len) {
  size_t esc_len;
  char *escaped;
  int n;
  if (!text || !text[0] || !out || out_len == 0U) return -1;
  esc_len = llm_json_escaped_len(text);
  if (esc_len == SIZE_MAX) return -1;
  escaped = (char *)malloc(esc_len + 1U);
  if (!escaped) return -1;
  if (json_escape(text, escaped, esc_len + 1U) != 0) {
    free(escaped);
    return -1;
  }
  n = snprintf(out, out_len,
               "{\"calls\":[{\"name\":\"message\",\"args\":{\"message\":\"%s\"}}]}",
               escaped);
  free(escaped);
  if (n < 0 || (size_t)n >= out_len) return LLM_ERR_MODEL_OUTPUT_TOO_LARGE;
  return 0;
}

/* Anthropic Messages: the first {"type":"text"} block in content[]. A
 * thinking, redacted_thinking, or tool_use block ahead of it is skipped;
 * a body with no text block at all is a refusal or a tool turn and fails
 * loudly rather than handing back an empty string. */
int llm_extract_anthropic_text(const char *response_json, char *out, size_t out_len) {
  JsonRef root, content_arr;
  size_t n;
  if (!response_json || !out || out_len == 0) return -1;
  if (json_ref_first_object(response_json, &root) != 0) return -1;
  if (json_ref_object_get_array(&root, "content", &content_arr) != 0) return -1;
  n = json_ref_array_size(&content_arr);
  for (size_t i = 0; i < n; ++i) {
    JsonRef block;
    char type[LLM_ID_MAX] = "";
    if (json_ref_array_get(&content_arr, i, &block) != 0) continue;
    if (block.type != JSON_REF_OBJECT) continue;
    (void)json_ref_object_get_string(&block, "type", type, sizeof(type));
    if (strcmp(type, "text") != 0) continue;
    if (json_ref_object_get_string(&block, "text", out, out_len) == 0) return 0;
    return -1;
  }
  return -1;
}

/* OpenAI-compatible Chat: choices[0].message.content. */
int llm_extract_openai_compat_text(const char *response_json, char *out, size_t out_len) {
  JsonRef root, choices_arr, first, message;
  if (!response_json || !out || out_len == 0) return -1;
  if (json_ref_first_object(response_json, &root) != 0) return -1;
  if (json_ref_object_get_array(&root, "choices", &choices_arr) != 0) return -1;
  if (json_ref_array_get(&choices_arr, 0, &first) != 0) return -1;
  if (json_ref_object_get_object(&first, "message", &message) != 0) return -1;
  return json_ref_object_get_string(&message, "content", out, out_len);
}

/* OpenAI Responses: the first output[] item of type "message", its first
 * content entry that carries text. Reasoning items precede it. */
int llm_extract_openai_responses_text(const char *response_json, char *out, size_t out_len) {
  JsonRef root, output_arr;
  size_t n;
  if (!response_json || !out || out_len == 0) return -1;
  if (json_ref_first_object(response_json, &root) != 0) return -1;
  if (json_ref_object_get_array(&root, "output", &output_arr) != 0) return -1;
  n = json_ref_array_size(&output_arr);
  for (size_t i = 0; i < n; ++i) {
    JsonRef item, content_arr;
    char type[LLM_ID_MAX] = "";
    if (json_ref_array_get(&output_arr, i, &item) != 0) continue;
    (void)json_ref_object_get_string(&item, "type", type, sizeof(type));
    if (strcmp(type, "message") != 0) continue;
    if (json_ref_object_get_array(&item, "content", &content_arr) != 0) continue;
    if (json_ref_array_size(&content_arr) > 0) {
      JsonRef content;
      if (json_ref_array_get(&content_arr, 0, &content) == 0 &&
          json_ref_object_get_string(&content, "text", out, out_len) == 0) {
        return 0;
      }
    }
  }
  return -1;
}

/* Gemini: candidates[0].content.parts[], first part that is not a thought.
 * A thinking model returns {"thought":true,...} parts ahead of the answer
 * when thoughts are included; the streaming decoder feeds one SSE event at
 * a time through here, so an event carrying only a thought part yields -1
 * and is treated as metadata. */
int llm_extract_gemini_text(const char *response_json, char *out, size_t out_len) {
  JsonRef root, candidates_arr, candidate, content, parts;
  size_t n;
  if (!response_json || !out || out_len == 0) return -1;
  if (json_ref_first_object(response_json, &root) != 0) return -1;
  if (json_ref_object_get_array(&root, "candidates", &candidates_arr) != 0) return -1;
  if (json_ref_array_get(&candidates_arr, 0, &candidate) != 0) return -1;
  if (json_ref_object_get_object(&candidate, "content", &content) != 0) return -1;
  if (json_ref_object_get_array(&content, "parts", &parts) != 0) return -1;
  n = json_ref_array_size(&parts);
  for (size_t i = 0; i < n; ++i) {
    JsonRef part;
    int thought = 0;
    if (json_ref_array_get(&parts, i, &part) != 0) continue;
    if (part.type != JSON_REF_OBJECT) continue;
    if (json_ref_object_get_bool(&part, "thought", &thought) == 0 && thought) continue;
    if (json_ref_object_get_string(&part, "text", out, out_len) == 0) return 0;
  }
  return -1;
}

int llm_extract_anthropic_tool_calls(const char *response_json,
                                     LlmToolCallList *out) {
  JsonRef root, content_arr;
  size_t n;
  if (!response_json || !out) return -1;
  if (json_ref_first_object(response_json, &root) != 0) return 0;
  if (json_ref_object_get_array(&root, "content", &content_arr) != 0) return 0;
  n = json_ref_array_size(&content_arr);
  for (size_t i = 0; i < n; ++i) {
    JsonRef block, input_ref;
    char type[LLM_ID_MAX] = "", name[LLM_NAME_MAX] = "";
    char *compact = NULL;
    if (json_ref_array_get(&content_arr, i, &block) != 0 ||
        block.type != JSON_REF_OBJECT)
      continue;
    if (json_ref_object_get_string(&block, "type", type, sizeof(type)) != 0 ||
        strcmp(type, "tool_use") != 0)
      continue;
    if (json_ref_object_get_string(&block, "name", name, sizeof(name)) != 0 ||
        !name[0])
      return -1;
    if (json_ref_object_get_object(&block, "input", &input_ref) == 0)
      compact = json_ref_value_compact_dup(&input_ref);
    else
      compact = strdup("{}");
    if (!compact ||
        llm_tool_calls_add(out, (int)i, name, compact) != 0) {
      free(compact);
      return -1;
    }
    free(compact);
  }
  return (int)out->count;
}

int llm_extract_openai_compat_tool_calls(const char *response_json,
                                         LlmToolCallList *out) {
  JsonRef root, choices_arr, first, message, calls_arr;
  size_t n;
  if (!response_json || !out) return -1;
  if (json_ref_first_object(response_json, &root) != 0 ||
      json_ref_object_get_array(&root, "choices", &choices_arr) != 0 ||
      json_ref_array_get(&choices_arr, 0, &first) != 0 ||
      json_ref_object_get_object(&first, "message", &message) != 0 ||
      json_ref_object_get_array(&message, "tool_calls", &calls_arr) != 0)
    return 0;
  n = json_ref_array_size(&calls_arr);
  for (size_t i = 0; i < n; ++i) {
    JsonRef item, fn, args_ref;
    char name[LLM_NAME_MAX] = "";
    char *args_str = NULL;
    if (json_ref_array_get(&calls_arr, i, &item) != 0 ||
        json_ref_object_get_object(&item, "function", &fn) != 0 ||
        json_ref_object_get_string(&fn, "name", name, sizeof(name)) != 0 ||
        !name[0])
      return -1;
    if (json_ref_object_get(&fn, "arguments", &args_ref) == 0 &&
        args_ref.type == JSON_REF_STRING)
      args_str = json_ref_string_dup(&args_ref);
    else
      args_str = strdup("{}");
    if (!args_str || llm_tool_calls_add(out, (int)i, name, args_str) != 0) {
      free(args_str);
      return -1;
    }
    free(args_str);
  }
  return (int)out->count;
}

int llm_extract_openai_responses_tool_calls(const char *response_json,
                                            LlmToolCallList *out) {
  JsonRef root, output_arr;
  size_t n;
  if (!response_json || !out) return -1;
  if (json_ref_first_object(response_json, &root) != 0 ||
      json_ref_object_get_array(&root, "output", &output_arr) != 0)
    return 0;
  n = json_ref_array_size(&output_arr);
  for (size_t i = 0; i < n; ++i) {
    JsonRef item, args_ref;
    char type[LLM_ID_MAX] = "", name[LLM_NAME_MAX] = "";
    char *args_str = NULL;
    if (json_ref_array_get(&output_arr, i, &item) != 0 ||
        item.type != JSON_REF_OBJECT)
      continue;
    if (json_ref_object_get_string(&item, "type", type, sizeof(type)) != 0 ||
        strcmp(type, "function_call") != 0)
      continue;
    if (json_ref_object_get_string(&item, "name", name, sizeof(name)) != 0 ||
        !name[0])
      return -1;
    if (json_ref_object_get(&item, "arguments", &args_ref) == 0 &&
        args_ref.type == JSON_REF_STRING)
      args_str = json_ref_string_dup(&args_ref);
    else
      args_str = strdup("{}");
    if (!args_str || llm_tool_calls_add(out, (int)i, name, args_str) != 0) {
      free(args_str);
      return -1;
    }
    free(args_str);
  }
  return (int)out->count;
}

int llm_extract_gemini_tool_calls(const char *response_json,
                                  LlmToolCallList *out) {
  JsonRef root, candidates_arr, candidate, content, parts;
  size_t n;
  if (!response_json || !out) return -1;
  if (json_ref_first_object(response_json, &root) != 0 ||
      json_ref_object_get_array(&root, "candidates", &candidates_arr) != 0 ||
      json_ref_array_get(&candidates_arr, 0, &candidate) != 0 ||
      json_ref_object_get_object(&candidate, "content", &content) != 0 ||
      json_ref_object_get_array(&content, "parts", &parts) != 0)
    return 0;
  n = json_ref_array_size(&parts);
  for (size_t i = 0; i < n; ++i) {
    JsonRef part, fc, args_ref;
    int thought = 0;
    char name[LLM_NAME_MAX] = "";
    char *compact = NULL;
    if (json_ref_array_get(&parts, i, &part) != 0 ||
        part.type != JSON_REF_OBJECT)
      continue;
    if (json_ref_object_get_bool(&part, "thought", &thought) == 0 && thought)
      continue;
    if (json_ref_object_get_object(&part, "functionCall", &fc) != 0)
      continue;
    if (json_ref_object_get_string(&fc, "name", name, sizeof(name)) != 0 ||
        !name[0])
      return -1;
    if (json_ref_object_get_object(&fc, "args", &args_ref) == 0)
      compact = json_ref_value_compact_dup(&args_ref);
    else
      compact = strdup("{}");
    if (!compact ||
        llm_tool_calls_add(out, (int)out->count, name, compact) != 0) {
      free(compact);
      return -1;
    }
    free(compact);
  }
  return (int)out->count;
}

void llm_extract_anthropic_stop_reason(const char *response_json,
                                       char *out, size_t out_len) {
  JsonRef root;
  if (!out || out_len == 0) return;
  out[0] = '\0';
  if (!response_json || json_ref_first_object(response_json, &root) != 0) return;
  (void)json_ref_object_get_string(&root, "stop_reason", out, out_len);
}

void llm_extract_openai_compat_stop_reason(const char *response_json,
                                           char *out, size_t out_len) {
  JsonRef root, arr, first;
  if (!out || out_len == 0) return;
  out[0] = '\0';
  if (!response_json || json_ref_first_object(response_json, &root) != 0) return;
  if (json_ref_object_get_array(&root, "choices", &arr) == 0 &&
      json_ref_array_get(&arr, 0, &first) == 0)
    (void)json_ref_object_get_string(&first, "finish_reason", out, out_len);
}

void llm_extract_openai_responses_stop_reason(const char *response_json,
                                              char *out, size_t out_len) {
  JsonRef root;
  if (!out || out_len == 0) return;
  out[0] = '\0';
  if (!response_json || json_ref_first_object(response_json, &root) != 0) return;
  (void)json_ref_object_get_string(&root, "status", out, out_len);
}

void llm_extract_gemini_stop_reason(const char *response_json,
                                    char *out, size_t out_len) {
  JsonRef root, arr, first;
  if (!out || out_len == 0) return;
  out[0] = '\0';
  if (!response_json || json_ref_first_object(response_json, &root) != 0) return;
  if (json_ref_object_get_array(&root, "candidates", &arr) == 0 &&
      json_ref_array_get(&arr, 0, &first) == 0)
    (void)json_ref_object_get_string(&first, "finishReason", out, out_len);
}

void llm_extract_stop_reason(const char *provider_kind, const char *response_json,
                             char *out, size_t out_len) {
  const LlmKindSpec *spec;
  if (!out || out_len == 0) return;
  out[0] = '\0';
  if (!provider_kind || !response_json) return;
  spec = llm_kind_find(provider_kind);
  if (spec && spec->extract_stop_reason)
    spec->extract_stop_reason(response_json, out, out_len);
}
