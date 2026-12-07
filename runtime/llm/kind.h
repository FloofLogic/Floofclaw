#ifndef FCLAW_LLM_KIND_H
#define FCLAW_LLM_KIND_H

#include "llm.h"
#include "extract.h"
#include "../support/json.h"

#include <stddef.h>

typedef enum {
  LLM_KIND_MOCK = 0,
  LLM_KIND_ANTHROPIC,        /* "http" */
  LLM_KIND_OPENAI_CHAT,      /* "openai_chat" */
  LLM_KIND_OPENAI_COMPAT,    /* "openai_compat" */
  LLM_KIND_OPENAI_RESPONSES, /* "openai_responses" */
  LLM_KIND_GEMINI_KEY        /* "gemini_key" */
} LlmKindId;

typedef struct {
  char *text_delta;
  size_t text_delta_cap;
  /* Partial JSON fragment when streaming a native "message" tool call so
   * LlmMessageStream can decode incremental assistant_text_delta bytes. */
  char *tool_msg_json_delta;
  size_t tool_msg_json_cap;
  char *stop_reason;
  size_t stop_reason_cap;
  LlmUsage *usage;
  LlmToolCallList *tool_calls;
  int active_tool_index;
} LlmSseEventOut;

/* Single provider-kind descriptor. Every transport, validation, URL, header,
 * extraction, usage, and SSE dispatch looks up this table instead of
 * repeating kind-string ladders across separate files.
 *
 * extract_sse_event return values:
 *   1  : incremental text delta written to out->text_delta
 *   0  : metadata, usage, tool-call delta, stop-reason, or keepalive event
 *  -1  : buffer overflow or malformed event */
typedef struct {
  LlmKindId id;
  const char *name;
  int is_http;
  int supports_streaming;
  const char *extra_header;
  int (*accepts_media)(const char *media_type);
  int (*validate_effort)(const char *effort, char *err, size_t err_len);
  int (*build_url)(const LlmProfile *profile, const LlmProvider *provider,
                   int streaming, char *url_out, size_t url_out_len);
  int (*extract_text)(const char *response_json, char *out, size_t out_len);
  int (*extract_tool_calls)(const char *response_json, LlmToolCallList *out);
  void (*extract_stop_reason)(const char *response_json, char *out, size_t out_len);
  void (*extract_usage)(const char *response_json, LlmUsage *usage_out);
  int (*extract_sse_event)(const char *event_name, const char *data_json,
                           LlmSseEventOut *out);
} LlmKindSpec;

const LlmKindSpec *llm_kind_find(const char *kind_name);

/* Shared media MIME helpers reused by request serializers. */
int llm_media_is_openai_image(const char *media_type);
int llm_media_is_anthropic_image(const char *media_type);

/* Provider-specific usage extraction helpers defined in usage.c and bound into
 * the LlmKindSpec table so non-streaming and SSE paths share one formula. */
void llm_extract_usage_gemini_ref(const JsonRef *root, LlmUsage *usage_out);
void llm_extract_usage_openai_chat_ref(const JsonRef *root, LlmUsage *usage_out);
void llm_extract_usage_openai_responses_ref(const JsonRef *root, LlmUsage *usage_out);
void llm_extract_usage_anthropic_ref(const JsonRef *root, LlmUsage *usage_out);
void llm_extract_usage_anthropic_delta_ref(const JsonRef *root, LlmUsage *usage_out);

#endif
