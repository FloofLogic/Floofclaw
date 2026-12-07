#ifndef FCLAW_LLM_REQUEST_H
#define FCLAW_LLM_REQUEST_H

#include "llm.h"

/* Single prompt/body size contract shared by prompt assembly (agent_exec,
 * agent_runner) and request serialization (llm/call, llm/request).
 * A text prompt whose JSON-escaped length fits inside
 * LLM_TEXT_ESCAPED_PROMPT_MAX is guaranteed to fit inside a
 * LLM_TEXT_REQUEST_BODY_CAP buffer for every supported provider envelope. */
#define LLM_TEXT_ESCAPED_PROMPT_MAX ((size_t)LLM_PROMPT_MAX)
#define LLM_TEXT_REQUEST_ENVELOPE_RESERVE 1024U
#define LLM_TEXT_REQUEST_BODY_CAP \
  (LLM_TEXT_ESCAPED_PROMPT_MAX + LLM_TEXT_REQUEST_ENVELOPE_RESERVE)
/* Hard cap for structured v2 requests carrying system + multi-turn messages +
 * native tool schemas. Loud failure names measured bytes and this cap. */
#define LLM_STRUCTURED_REQUEST_MAX_BYTES 262144U

/* Wire-safe tool name mapping: providers like Anthropic/OpenAI disallow '.'
 * in function names, while FloofClaw's task.update intent contains a dot. */
const char *llm_tool_name_to_wire(const char *canonical_name);
const char *llm_tool_name_from_wire(const char *wire_name);

/* True when request + profile will emit structured system/messages/tools
 * rather than the flat text prompt fallback. */
int llm_request_uses_native_tools(const LlmProfile *profile,
                                  const LlmRequest *request);

typedef struct {
  char *data;
  size_t len;
  int owned;
} LlmRequestBody;

/* Measure the exact JSON-escaped byte length of text using the same escaping
 * rules as the provider serializers. */
size_t llm_json_escaped_len(const char *text);

/* Check text against the unified escaped-prompt boundary. Writes the exact
 * measured escaped byte count and cap when non-NULL; returns 0 if within
 * budget and -1 if it exceeds the boundary. */
int llm_prompt_check_budget(const char *prompt,
                            size_t *escaped_len_out,
                            size_t *cap_out);

/* Build the Gemini generateContent request body. escaped_prompt must already
 * be JSON-escaped by the transport. Kept as a pure provider-boundary helper
 * so request-shape behavior can be unit tested without libcurl.
 *
 * Gemini 2.5 maps low/medium/high effort to a bounded thinkingBudget;
 * newer Gemini models receive thinkingLevel. An empty effort omits
 * thinkingConfig so the selected model keeps its provider default. */
int llm_build_gemini_body(const LlmProfile *profile,
                          const char *escaped_prompt,
                          char *body, size_t body_len);

/* Validate the transport-neutral media list against the selected wire
 * protocol. This is deliberately model-agnostic: the provider remains the
 * authority on model capabilities, while MIME types that have no valid wire
 * representation fail before HTTP instead of being silently dropped. */
int llm_request_validate(const char *provider_kind, const LlmRequest *request,
                         char *err, size_t err_len);

/* Serialize one provider request with an exact byte length. Text-only calls
 * reuse caller scratch and allocate nothing; media calls own one exact-sized
 * dynamic JSON body, released by llm_request_body_free. When streaming is
 * non-zero, providers that select SSE via request body receive stream:true. */
int llm_request_body_build_ex(const LlmProfile *profile,
                              const char *provider_kind,
                              const LlmRequest *request,
                              int streaming,
                              char *text_scratch, size_t text_scratch_len,
                              LlmRequestBody *out,
                              char *err, size_t err_len);
int llm_request_body_build(const LlmProfile *profile,
                           const char *provider_kind,
                           const LlmRequest *request,
                           char *text_scratch, size_t text_scratch_len,
                           LlmRequestBody *out,
                           char *err, size_t err_len);
void llm_request_body_free(LlmRequestBody *body);

#endif
