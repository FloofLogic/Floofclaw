#include "kind.h"

#include "extract.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int llm_media_is_openai_image(const char *media_type) {
  if (!media_type) return 0;
  return strcmp(media_type, "image/png") == 0 ||
         strcmp(media_type, "image/jpeg") == 0 ||
         strcmp(media_type, "image/webp") == 0 ||
         strcmp(media_type, "image/gif") == 0;
}

int llm_media_is_anthropic_image(const char *media_type) {
  return llm_media_is_openai_image(media_type);
}

static int is_openai_document(const char *media_type) {
  if (!media_type) return 0;
  return strcmp(media_type, "application/pdf") == 0 ||
         strcmp(media_type, "text/plain") == 0 ||
         strcmp(media_type, "text/markdown") == 0 ||
         strcmp(media_type, "text/csv") == 0 ||
         strcmp(media_type, "application/json") == 0 ||
         strcmp(media_type, "application/msword") == 0 ||
         strcmp(media_type,
                "application/vnd.openxmlformats-officedocument."
                "wordprocessingml.document") == 0 ||
         strcmp(media_type, "application/vnd.ms-excel") == 0 ||
         strcmp(media_type,
                "application/vnd.openxmlformats-officedocument."
                "spreadsheetml.sheet") == 0 ||
         strcmp(media_type, "application/vnd.ms-powerpoint") == 0 ||
         strcmp(media_type,
                "application/vnd.openxmlformats-officedocument."
                "presentationml.presentation") == 0;
}

static int media_accept_mock(const char *media_type) {
  return media_type != NULL && media_type[0] != '\0';
}

static int media_accept_anthropic(const char *media_type) {
  return llm_media_is_anthropic_image(media_type) ||
         (media_type && strcmp(media_type, "application/pdf") == 0);
}

static int media_accept_openai_chat(const char *media_type) {
  return llm_media_is_openai_image(media_type);
}

static int media_accept_openai_responses(const char *media_type) {
  return llm_media_is_openai_image(media_type) ||
         is_openai_document(media_type);
}

static int media_accept_gemini(const char *media_type) {
  if (!media_type) return 0;
  return strncmp(media_type, "image/", 6U) == 0 ||
         strncmp(media_type, "audio/", 6U) == 0 ||
         strncmp(media_type, "video/", 6U) == 0 ||
         strcmp(media_type, "application/pdf") == 0;
}

static int validate_effort_anthropic(const char *effort,
                                     char *err, size_t err_len) {
  if (!effort || !effort[0]) return 0;
  if (strcmp(effort, "low") == 0 ||
      strcmp(effort, "medium") == 0 ||
      strcmp(effort, "high") == 0 ||
      strcmp(effort, "xhigh") == 0 ||
      strcmp(effort, "max") == 0)
    return 0;
  if (err && err_len > 0U)
    snprintf(err, err_len,
             "Anthropic effort must be low, medium, high, xhigh, or max");
  return -1;
}

static int build_url_plain(const LlmProfile *profile,
                           const LlmProvider *provider,
                           int streaming,
                           char *url_out, size_t url_out_len) {
  (void)profile;
  (void)streaming;
  if (!provider || !url_out || url_out_len == 0U) return -1;
  return snprintf(url_out, url_out_len, "%s", provider->url) < (int)url_out_len
             ? 0 : -1;
}

static int build_url_gemini(const LlmProfile *profile,
                            const LlmProvider *provider,
                            int streaming,
                            char *url_out, size_t url_out_len) {
  if (!profile || !provider || !url_out || url_out_len == 0U) return -1;
  return snprintf(url_out, url_out_len, "%s/models/%s:%s%s",
                  provider->url, profile->model,
                  streaming ? "streamGenerateContent" : "generateContent",
                  streaming ? "?alt=sse" : "") < (int)url_out_len
             ? 0 : -1;
}

static void extract_usage_anthropic(const char *response_json,
                                    LlmUsage *usage_out) {
  JsonRef root;
  if (!response_json || !usage_out) return;
  if (json_ref_first_object(response_json, &root) != 0) return;
  llm_extract_usage_anthropic_ref(&root, usage_out);
}

static void extract_usage_openai_chat(const char *response_json,
                                      LlmUsage *usage_out) {
  JsonRef root;
  if (!response_json || !usage_out) return;
  if (json_ref_first_object(response_json, &root) != 0) return;
  llm_extract_usage_openai_chat_ref(&root, usage_out);
}

static void extract_usage_openai_responses(const char *response_json,
                                           LlmUsage *usage_out) {
  JsonRef root;
  if (!response_json || !usage_out) return;
  if (json_ref_first_object(response_json, &root) != 0) return;
  llm_extract_usage_openai_responses_ref(&root, usage_out);
}

static void extract_usage_gemini(const char *response_json,
                                 LlmUsage *usage_out) {
  JsonRef root;
  if (!response_json || !usage_out) return;
  if (json_ref_first_object(response_json, &root) != 0) return;
  llm_extract_usage_gemini_ref(&root, usage_out);
}

static void copy_nonempty(const char *src, char *dst, size_t dst_len) {
  if (!src || !src[0] || !dst || dst_len == 0U) return;
  snprintf(dst, dst_len, "%s", src);
}

static int copy_string_field_strict(const JsonRef *obj, const char *key,
                                    char *out, size_t out_len) {
  JsonRef ref;
  if (json_ref_object_get(obj, key, &ref) != 0 ||
      ref.type != JSON_REF_STRING)
    return 0;
  if (json_ref_string_copy(&ref, out, out_len) != 0) return -1;
  return out[0] ? 1 : 0;
}

static void copy_tool_msg_fragment(LlmSseEventOut *out,
                                   const LlmToolCall *slot,
                                   const char *fragment) {
  if (!out || !out->tool_msg_json_delta || out->tool_msg_json_cap == 0U ||
      !slot || !fragment || !fragment[0])
    return;
  if (strcmp(slot->name, "message") != 0) return;
  snprintf(out->tool_msg_json_delta, out->tool_msg_json_cap, "%s", fragment);
}

static int extract_sse_anthropic(const char *event_name, const char *data_json,
                                 LlmSseEventOut *out) {
  JsonRef root;
  char type[LLM_ID_MAX] = "";
  if (!out) return -1;
  if (out->text_delta && out->text_delta_cap > 0U) out->text_delta[0] = '\0';
  if (out->tool_msg_json_delta && out->tool_msg_json_cap > 0U)
    out->tool_msg_json_delta[0] = '\0';
  if (!data_json || json_ref_first_object(data_json, &root) != 0) return 0;
  if (json_ref_object_get_string(&root, "type", type, sizeof(type)) != 0 &&
      event_name && event_name[0])
    snprintf(type, sizeof(type), "%s", event_name);

  if (strcmp(type, "message_start") == 0) {
    JsonRef msg;
    if (out->usage && json_ref_object_get_object(&root, "message", &msg) == 0)
      llm_extract_usage_anthropic_ref(&msg, out->usage);
    return 0;
  }
  if (strcmp(type, "content_block_start") == 0) {
    JsonRef cb;
    char cb_type[LLM_ID_MAX] = "", name[LLM_NAME_MAX] = "";
    long long idx = 0;
    if (out->tool_calls &&
        json_ref_object_get_object(&root, "content_block", &cb) == 0 &&
        json_ref_object_get_string(&cb, "type", cb_type, sizeof(cb_type)) == 0 &&
        strcmp(cb_type, "tool_use") == 0 &&
        json_ref_object_get_string(&cb, "name", name, sizeof(name)) == 0 &&
        name[0]) {
      (void)json_ref_object_get_long(&root, "index", &idx);
      out->active_tool_index = (int)idx;
      if (llm_tool_calls_add(out->tool_calls, (int)idx, name, "") != 0)
        return -1;
    }
    return 0;
  }
  if (strcmp(type, "content_block_delta") == 0) {
    JsonRef delta;
    char dtype[LLM_ID_MAX] = "";
    if (json_ref_object_get_object(&root, "delta", &delta) != 0) return 0;
    if (json_ref_object_get_string(&delta, "type", dtype, sizeof(dtype)) != 0)
      return 0;
    if (strcmp(dtype, "text_delta") == 0) {
      if (!out->text_delta || out->text_delta_cap == 0U) return 0;
      return copy_string_field_strict(&delta, "text",
                                      out->text_delta, out->text_delta_cap);
    }
    if (strcmp(dtype, "input_json_delta") == 0 && out->tool_calls) {
      JsonRef pj;
      long long idx = out->active_tool_index;
      char *frag = NULL;
      (void)json_ref_object_get_long(&root, "index", &idx);
      if (json_ref_object_get(&delta, "partial_json", &pj) == 0 &&
          pj.type == JSON_REF_STRING) {
        frag = json_ref_string_dup(&pj);
        if (!frag) return -1;
        if (llm_tool_calls_add(out->tool_calls, (int)idx, NULL, frag) != 0) {
          free(frag);
          return -1;
        }
        copy_tool_msg_fragment(
            out, llm_tool_calls_find_index(out->tool_calls, (int)idx), frag);
        free(frag);
      }
      return 0;
    }
    return 0;
  }
  if (strcmp(type, "message_delta") == 0) {
    JsonRef delta;
    char reason[LLM_ID_MAX] = "";
    if (json_ref_object_get_object(&root, "delta", &delta) == 0 &&
        json_ref_object_get_string(&delta, "stop_reason", reason,
                                   sizeof(reason)) == 0)
      copy_nonempty(reason, out->stop_reason, out->stop_reason_cap);
    if (out->usage) llm_extract_usage_anthropic_delta_ref(&root, out->usage);
    return 0;
  }
  return 0;
}

static int extract_sse_openai_chat(const char *event_name, const char *data_json,
                                   LlmSseEventOut *out) {
  JsonRef root, choices, first, delta, tcalls;
  char reason[LLM_ID_MAX] = "";
  (void)event_name;
  if (!out) return -1;
  if (out->text_delta && out->text_delta_cap > 0U) out->text_delta[0] = '\0';
  if (out->tool_msg_json_delta && out->tool_msg_json_cap > 0U)
    out->tool_msg_json_delta[0] = '\0';
  if (!data_json || json_ref_first_object(data_json, &root) != 0) return 0;
  if (out->usage) llm_extract_usage_openai_chat_ref(&root, out->usage);
  if (json_ref_object_get_array(&root, "choices", &choices) != 0 ||
      json_ref_array_get(&choices, 0, &first) != 0 ||
      first.type != JSON_REF_OBJECT)
    return 0;
  if (json_ref_object_get_string(&first, "finish_reason", reason,
                                 sizeof(reason)) == 0)
    copy_nonempty(reason, out->stop_reason, out->stop_reason_cap);
  if (json_ref_object_get_object(&first, "delta", &delta) != 0) return 0;
  if (out->tool_calls &&
      json_ref_object_get_array(&delta, "tool_calls", &tcalls) == 0) {
    size_t n = json_ref_array_size(&tcalls);
    for (size_t i = 0; i < n; ++i) {
      JsonRef tc, fn, args_ref;
      long long idx = (long long)i;
      char name[LLM_NAME_MAX] = "";
      char *frag = NULL;
      if (json_ref_array_get(&tcalls, i, &tc) != 0 ||
          tc.type != JSON_REF_OBJECT)
        continue;
      (void)json_ref_object_get_long(&tc, "index", &idx);
      if (json_ref_object_get_object(&tc, "function", &fn) == 0) {
        (void)json_ref_object_get_string(&fn, "name", name, sizeof(name));
        if (json_ref_object_get(&fn, "arguments", &args_ref) == 0 &&
            args_ref.type == JSON_REF_STRING)
          frag = json_ref_string_dup(&args_ref);
      }
      if (name[0] || (frag && frag[0])) {
        if (llm_tool_calls_add(out->tool_calls, (int)idx,
                               name[0] ? name : NULL,
                               frag ? frag : "") != 0) {
          free(frag);
          return -1;
        }
        copy_tool_msg_fragment(
            out, llm_tool_calls_find_index(out->tool_calls, (int)idx), frag);
      }
      free(frag);
    }
  }
  if (!out->text_delta || out->text_delta_cap == 0U) return 0;
  return copy_string_field_strict(&delta, "content",
                                  out->text_delta, out->text_delta_cap);
}

static int extract_sse_openai_responses(const char *event_name,
                                        const char *data_json,
                                        LlmSseEventOut *out) {
  JsonRef root;
  char type[LLM_ID_MAX] = "";
  if (!out) return -1;
  if (out->text_delta && out->text_delta_cap > 0U) out->text_delta[0] = '\0';
  if (out->tool_msg_json_delta && out->tool_msg_json_cap > 0U)
    out->tool_msg_json_delta[0] = '\0';
  if (!data_json || json_ref_first_object(data_json, &root) != 0) return 0;
  if (json_ref_object_get_string(&root, "type", type, sizeof(type)) != 0 &&
      event_name && event_name[0])
    snprintf(type, sizeof(type), "%s", event_name);

  if (strcmp(type, "response.output_text.delta") == 0) {
    if (!out->text_delta || out->text_delta_cap == 0U) return 0;
    return copy_string_field_strict(&root, "delta",
                                    out->text_delta, out->text_delta_cap);
  }
  if (strcmp(type, "response.output_item.added") == 0 && out->tool_calls) {
    JsonRef item;
    char itype[LLM_ID_MAX] = "", name[LLM_NAME_MAX] = "";
    long long idx = 0;
    if (json_ref_object_get_object(&root, "item", &item) == 0 &&
        json_ref_object_get_string(&item, "type", itype, sizeof(itype)) == 0 &&
        strcmp(itype, "function_call") == 0 &&
        json_ref_object_get_string(&item, "name", name, sizeof(name)) == 0 &&
        name[0]) {
      (void)json_ref_object_get_long(&root, "output_index", &idx);
      out->active_tool_index = (int)idx;
      if (llm_tool_calls_add(out->tool_calls, (int)idx, name, "") != 0)
        return -1;
    }
    return 0;
  }
  if (strcmp(type, "response.function_call_arguments.delta") == 0 &&
      out->tool_calls) {
    JsonRef dref;
    long long idx = out->active_tool_index;
    char *frag = NULL;
    (void)json_ref_object_get_long(&root, "output_index", &idx);
    if (json_ref_object_get(&root, "delta", &dref) == 0 &&
        dref.type == JSON_REF_STRING) {
      frag = json_ref_string_dup(&dref);
      if (!frag) return -1;
      if (llm_tool_calls_add(out->tool_calls, (int)idx, NULL, frag) != 0) {
        free(frag);
        return -1;
      }
      copy_tool_msg_fragment(
          out, llm_tool_calls_find_index(out->tool_calls, (int)idx), frag);
      free(frag);
    }
    return 0;
  }
  if (strcmp(type, "response.output_item.done") == 0 && out->tool_calls) {
    JsonRef item, args_ref;
    char itype[LLM_ID_MAX] = "", name[LLM_NAME_MAX] = "";
    long long idx = 0;
    if (json_ref_object_get_object(&root, "item", &item) == 0 &&
        json_ref_object_get_string(&item, "type", itype, sizeof(itype)) == 0 &&
        strcmp(itype, "function_call") == 0 &&
        json_ref_object_get_string(&item, "name", name, sizeof(name)) == 0 &&
        name[0]) {
      const LlmToolCall *existing;
      (void)json_ref_object_get_long(&root, "output_index", &idx);
      existing = llm_tool_calls_find_index(out->tool_calls, (int)idx);
      if ((!existing || existing->args_len == 0U) &&
          json_ref_object_get(&item, "arguments", &args_ref) == 0 &&
          args_ref.type == JSON_REF_STRING) {
        char *args_str = json_ref_string_dup(&args_ref);
        if (!args_str) return -1;
        if (llm_tool_calls_add(out->tool_calls, (int)idx, name, args_str) != 0) {
          free(args_str);
          return -1;
        }
        copy_tool_msg_fragment(
            out, llm_tool_calls_find_index(out->tool_calls, (int)idx), args_str);
        free(args_str);
      }
    }
    return 0;
  }
  if (strcmp(type, "response.completed") == 0 ||
      strcmp(type, "response.incomplete") == 0 ||
      strcmp(type, "response.failed") == 0) {
    JsonRef resp;
    char status[LLM_ID_MAX] = "";
    if (json_ref_object_get_object(&root, "response", &resp) == 0) {
      if (json_ref_object_get_string(&resp, "status", status,
                                     sizeof(status)) == 0)
        copy_nonempty(status, out->stop_reason, out->stop_reason_cap);
      if (out->usage) llm_extract_usage_openai_responses_ref(&resp, out->usage);
    }
    return 0;
  }
  return 0;
}

static int extract_sse_gemini(const char *event_name, const char *data_json,
                              LlmSseEventOut *out) {
  char reason[LLM_ID_MAX] = "";
  (void)event_name;
  if (!out) return -1;
  if (out->text_delta && out->text_delta_cap > 0U) out->text_delta[0] = '\0';
  if (out->tool_msg_json_delta && out->tool_msg_json_cap > 0U)
    out->tool_msg_json_delta[0] = '\0';
  if (!data_json) return 0;
  if (out->usage) extract_usage_gemini(data_json, out->usage);
  llm_extract_gemini_stop_reason(data_json, reason, sizeof(reason));
  copy_nonempty(reason, out->stop_reason, out->stop_reason_cap);
  if (out->tool_calls) {
    size_t before = out->tool_calls->count;
    if (llm_extract_gemini_tool_calls(data_json, out->tool_calls) < 0)
      return -1;
    if (out->tool_calls->count > before) {
      const LlmToolCall *added = &out->tool_calls->calls[out->tool_calls->count - 1U];
      copy_tool_msg_fragment(out, added, added->args);
    }
  }
  if (!out->text_delta || out->text_delta_cap == 0U) return 0;
  if (llm_extract_gemini_text(data_json, out->text_delta, out->text_delta_cap) != 0)
    return 0;
  return out->text_delta[0] ? 1 : 0;
}

static const LlmKindSpec g_llm_kinds[] = {
  {
    .id = LLM_KIND_MOCK,
    .name = "mock",
    .is_http = 0,
    .supports_streaming = 0,
    .extra_header = NULL,
    .accepts_media = media_accept_mock,
    .validate_effort = NULL,
    .build_url = NULL,
    .extract_text = NULL,
    .extract_tool_calls = NULL,
    .extract_stop_reason = NULL,
    .extract_usage = NULL,
    .extract_sse_event = NULL
  },
  {
    .id = LLM_KIND_ANTHROPIC,
    .name = "http",
    .is_http = 1,
    .supports_streaming = 1,
    .extra_header = "anthropic-version: 2023-06-01",
    .accepts_media = media_accept_anthropic,
    .validate_effort = validate_effort_anthropic,
    .build_url = build_url_plain,
    .extract_text = llm_extract_anthropic_text,
    .extract_tool_calls = llm_extract_anthropic_tool_calls,
    .extract_stop_reason = llm_extract_anthropic_stop_reason,
    .extract_usage = extract_usage_anthropic,
    .extract_sse_event = extract_sse_anthropic
  },
  {
    .id = LLM_KIND_OPENAI_CHAT,
    .name = "openai_chat",
    .is_http = 1,
    .supports_streaming = 1,
    .extra_header = NULL,
    .accepts_media = media_accept_openai_chat,
    .validate_effort = NULL,
    .build_url = build_url_plain,
    .extract_text = llm_extract_openai_compat_text,
    .extract_tool_calls = llm_extract_openai_compat_tool_calls,
    .extract_stop_reason = llm_extract_openai_compat_stop_reason,
    .extract_usage = extract_usage_openai_chat,
    .extract_sse_event = extract_sse_openai_chat
  },
  {
    .id = LLM_KIND_OPENAI_COMPAT,
    .name = "openai_compat",
    .is_http = 1,
    .supports_streaming = 1,
    .extra_header = NULL,
    .accepts_media = media_accept_openai_chat,
    .validate_effort = NULL,
    .build_url = build_url_plain,
    .extract_text = llm_extract_openai_compat_text,
    .extract_tool_calls = llm_extract_openai_compat_tool_calls,
    .extract_stop_reason = llm_extract_openai_compat_stop_reason,
    .extract_usage = extract_usage_openai_chat,
    .extract_sse_event = extract_sse_openai_chat
  },
  {
    .id = LLM_KIND_OPENAI_RESPONSES,
    .name = "openai_responses",
    .is_http = 1,
    .supports_streaming = 1,
    .extra_header = NULL,
    .accepts_media = media_accept_openai_responses,
    .validate_effort = NULL,
    .build_url = build_url_plain,
    .extract_text = llm_extract_openai_responses_text,
    .extract_tool_calls = llm_extract_openai_responses_tool_calls,
    .extract_stop_reason = llm_extract_openai_responses_stop_reason,
    .extract_usage = extract_usage_openai_responses,
    .extract_sse_event = extract_sse_openai_responses
  },
  {
    .id = LLM_KIND_GEMINI_KEY,
    .name = "gemini_key",
    .is_http = 1,
    .supports_streaming = 1,
    .extra_header = NULL,
    .accepts_media = media_accept_gemini,
    .validate_effort = NULL,
    .build_url = build_url_gemini,
    .extract_text = llm_extract_gemini_text,
    .extract_tool_calls = llm_extract_gemini_tool_calls,
    .extract_stop_reason = llm_extract_gemini_stop_reason,
    .extract_usage = extract_usage_gemini,
    .extract_sse_event = extract_sse_gemini
  }
};

const LlmKindSpec *llm_kind_find(const char *kind_name) {
  if (!kind_name || !kind_name[0]) return NULL;
  for (size_t i = 0; i < sizeof(g_llm_kinds) / sizeof(g_llm_kinds[0]); ++i) {
    if (strcmp(g_llm_kinds[i].name, kind_name) == 0)
      return &g_llm_kinds[i];
  }
  return NULL;
}
