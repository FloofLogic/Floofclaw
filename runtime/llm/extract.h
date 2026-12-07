#ifndef FCLAW_LLM_EXTRACT_H
#define FCLAW_LLM_EXTRACT_H

#include "llm.h"

#include <stddef.h>

#define LLM_MAX_TOOL_CALLS 16

typedef struct {
  char name[LLM_NAME_MAX];
  char *args;
  size_t args_len;
  size_t args_cap;
  int index;
} LlmToolCall;

typedef struct {
  LlmToolCall calls[LLM_MAX_TOOL_CALLS];
  size_t count;
  size_t total_args_bytes;
} LlmToolCallList;

void llm_tool_calls_free(LlmToolCallList *list);
int llm_tool_calls_add(LlmToolCallList *list, int index,
                       const char *name, const char *args_fragment);
const LlmToolCall *llm_tool_calls_find_index(const LlmToolCallList *list,
                                             int index);
int llm_tool_calls_to_json(const LlmToolCallList *list,
                           char *out, size_t out_len);
int llm_plain_text_to_message_call(const char *text,
                                   char *out, size_t out_len);

/* Pull the model's text out of a provider response body. Each extractor
 * returns 0 and writes the text on success, -1 when the body carries no
 * text block. They are provider-shape functions with no transport or
 * runtime dependency so the unit gate can pin them against canned bodies.
 *
 * Anthropic: content[] is walked for the first {"type":"text"} block. On
 * Claude Opus 5 and Sonnet 5 a response that thinks LEADS with a
 * {"type":"thinking"} block (empty text under the default display), so
 * content[0] is not where the answer lives. Gemini: candidates[0]'s parts
 * are walked for the first part that is not a thought. */
int llm_extract_anthropic_text(const char *response_json, char *out, size_t out_len);
int llm_extract_openai_compat_text(const char *response_json, char *out, size_t out_len);
int llm_extract_openai_responses_text(const char *response_json, char *out, size_t out_len);
int llm_extract_gemini_text(const char *response_json, char *out, size_t out_len);

/* Pull native tool calls from a non-streaming provider body. Returns the
 * number of calls extracted (>= 0), or -1 on overflow/malformed call. */
int llm_extract_anthropic_tool_calls(const char *response_json,
                                     LlmToolCallList *out);
int llm_extract_openai_compat_tool_calls(const char *response_json,
                                         LlmToolCallList *out);
int llm_extract_openai_responses_tool_calls(const char *response_json,
                                            LlmToolCallList *out);
int llm_extract_gemini_tool_calls(const char *response_json,
                                  LlmToolCallList *out);

void llm_extract_anthropic_stop_reason(const char *response_json,
                                       char *out, size_t out_len);
void llm_extract_openai_compat_stop_reason(const char *response_json,
                                           char *out, size_t out_len);
void llm_extract_openai_responses_stop_reason(const char *response_json,
                                              char *out, size_t out_len);
void llm_extract_gemini_stop_reason(const char *response_json,
                                    char *out, size_t out_len);

/* The provider's own stop reason, for the failure line when no text was
 * extracted: Anthropic stop_reason, OpenAI choices[0].finish_reason,
 * Responses status, Gemini candidates[0].finishReason. Empty when absent. */
void llm_extract_stop_reason(const char *provider_kind, const char *response_json,
                             char *out, size_t out_len);

#endif
