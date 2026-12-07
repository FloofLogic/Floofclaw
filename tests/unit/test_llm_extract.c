#include "test_support.h"

#include "../../runtime/llm/extract.h"
#include "../../runtime/llm/kind.h"

#include <string.h>

/* Claude Opus 5 / Sonnet 5 think by default and lead with a thinking
 * block whose text is empty under the default display; the answer is the
 * first text block, wherever it sits. */
int anthropic_text_follows_a_thinking_block(void) {
  char out[256] = "";
  int rc = 0;
  const char *body =
      "{\"id\":\"msg_01\",\"type\":\"message\",\"role\":\"assistant\","
      "\"model\":\"claude-opus-5\",\"content\":["
      "{\"type\":\"thinking\",\"thinking\":\"\",\"signature\":\"sig\"},"
      "{\"type\":\"text\",\"text\":\"{\\\"calls\\\":[]}\"}],"
      "\"stop_reason\":\"end_turn\",\"usage\":{\"input_tokens\":10,\"output_tokens\":4}}";
  rc |= expect(llm_extract_anthropic_text(body, out, sizeof(out)) == 0,
               "a text block after a thinking block is extracted");
  rc |= expect(strcmp(out, "{\"calls\":[]}") == 0,
               "the extracted text is the text block, not the thinking block");
  return rc;
}

/* The pre-5 shape (Sonnet 4.6 without thinking) still extracts. */
int anthropic_first_block_text_still_extracts(void) {
  char out[64] = "";
  int rc = 0;
  const char *body = "{\"content\":[{\"type\":\"text\",\"text\":\"hi\"}],"
                     "\"stop_reason\":\"end_turn\"}";
  rc |= expect(llm_extract_anthropic_text(body, out, sizeof(out)) == 0 &&
                   strcmp(out, "hi") == 0,
               "a leading text block extracts as before");
  return rc;
}

/* A body with no text block is a refusal or a tool turn: fail loudly and
 * name the provider's stop reason rather than hand back an empty string. */
int anthropic_without_a_text_block_fails_with_its_stop_reason(void) {
  char out[64] = "untouched";
  char reason[32] = "";
  int rc = 0;
  const char *body = "{\"content\":[{\"type\":\"thinking\",\"thinking\":\"\"}],"
                     "\"stop_reason\":\"refusal\","
                     "\"stop_details\":{\"type\":\"refusal\",\"category\":\"cyber\"}}";
  rc |= expect(llm_extract_anthropic_text(body, out, sizeof(out)) != 0,
               "a thinking-only body does not extract");
  llm_extract_stop_reason("http", body, reason, sizeof(reason));
  rc |= expect(strcmp(reason, "refusal") == 0,
               "the stop reason names the refusal");
  return rc;
}

/* Gemini thinking models return thought parts ahead of the answer when
 * thoughts are included; the answer is the first non-thought part. */
int gemini_text_skips_thought_parts(void) {
  char out[64] = "";
  char reason[32] = "";
  int rc = 0;
  const char *body =
      "{\"candidates\":[{\"content\":{\"parts\":["
      "{\"thought\":true,\"text\":\"let me think\"},"
      "{\"text\":\"{\\\"calls\\\":[]}\"}],\"role\":\"model\"},"
      "\"finishReason\":\"STOP\"}]}";
  rc |= expect(llm_extract_gemini_text(body, out, sizeof(out)) == 0 &&
                   strcmp(out, "{\"calls\":[]}") == 0,
               "the first non-thought part is the model text");
  llm_extract_stop_reason("gemini_key", body, reason, sizeof(reason));
  rc |= expect(strcmp(reason, "STOP") == 0, "the Gemini finish reason is read");
  return rc;
}

/* The OpenAI shapes are unchanged; pin them so a refactor cannot drift. */
int openai_chat_and_responses_text_extract_as_before(void) {
  char out[64] = "";
  char reason[32] = "";
  int rc = 0;
  const char *chat = "{\"choices\":[{\"message\":{\"role\":\"assistant\","
                     "\"content\":\"chat-ok\"},\"finish_reason\":\"stop\"}]}";
  const char *responses =
      "{\"status\":\"completed\",\"output\":["
      "{\"type\":\"reasoning\",\"summary\":[]},"
      "{\"type\":\"message\",\"content\":[{\"type\":\"output_text\","
      "\"text\":\"responses-ok\"}]}]}";
  rc |= expect(llm_extract_openai_compat_text(chat, out, sizeof(out)) == 0 &&
                   strcmp(out, "chat-ok") == 0,
               "chat completions content extracts");
  llm_extract_stop_reason("openai_chat", chat, reason, sizeof(reason));
  rc |= expect(strcmp(reason, "stop") == 0, "the chat finish reason is read");
  rc |= expect(llm_extract_openai_responses_text(responses, out, sizeof(out)) == 0 &&
                   strcmp(out, "responses-ok") == 0,
               "the Responses message item after a reasoning item extracts");
  llm_extract_stop_reason("openai_responses", responses, reason, sizeof(reason));
  rc |= expect(strcmp(reason, "completed") == 0, "the Responses status is read");
  return rc;
}

int llm_sse_event_extractors_cover_all_four_http_providers(void) {
  const LlmKindSpec *spec;
  char delta[256];
  char tool_msg[256];
  char stop[64];
  LlmUsage usage;
  LlmToolCallList tcalls;
  LlmSseEventOut ev;
  int rc = 0;

  memset(&tcalls, 0, sizeof(tcalls));
  memset(&ev, 0, sizeof(ev));
  ev.text_delta = delta;
  ev.text_delta_cap = sizeof(delta);
  ev.tool_msg_json_delta = tool_msg;
  ev.tool_msg_json_cap = sizeof(tool_msg);
  ev.stop_reason = stop;
  ev.stop_reason_cap = sizeof(stop);
  ev.usage = &usage;
  ev.tool_calls = &tcalls;

  /* 1. Anthropic: message_start cache+input, thinking_delta skipped,
   * text_delta emitted, message_delta updates output without wiping input. */
  spec = llm_kind_find("http");
  memset(&usage, 0, sizeof(usage));
  stop[0] = '\0';
  rc |= expect(spec && spec->extract_sse_event(
                   "message_start",
                   "{\"type\":\"message_start\",\"message\":{\"usage\":{"
                   "\"input_tokens\":20,\"cache_read_input_tokens\":100,"
                   "\"cache_creation_input_tokens\":30,\"output_tokens\":1}}}",
                   &ev) == 0,
               "Anthropic message_start parses usage");
  rc |= expect(usage.input_tokens == 150 &&
                   usage.provider_cached_input_tokens == 100 &&
                   usage.provider_cache_creation_input_tokens == 30,
               "Anthropic message_start folds cache tokens into input_tokens");
  rc |= expect(spec->extract_sse_event(
                   "content_block_delta",
                   "{\"type\":\"content_block_delta\",\"index\":0,"
                   "\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"hmm\"}}",
                   &ev) == 0,
               "Anthropic thinking_delta is skipped");
  rc |= expect(spec->extract_sse_event(
                   "content_block_delta",
                   "{\"type\":\"content_block_delta\",\"index\":1,"
                   "\"delta\":{\"type\":\"text_delta\",\"text\":\"hi\"}}",
                   &ev) == 1 &&
                   strcmp(delta, "hi") == 0,
               "Anthropic text_delta extracts text");
  rc |= expect(spec->extract_sse_event(
                   "message_delta",
                   "{\"type\":\"message_delta\","
                   "\"delta\":{\"stop_reason\":\"end_turn\"},"
                   "\"usage\":{\"output_tokens\":42}}",
                   &ev) == 0,
               "Anthropic message_delta updates stop_reason and output_tokens");
  rc |= expect(strcmp(stop, "end_turn") == 0 &&
                   usage.input_tokens == 150 && usage.output_tokens == 42 &&
                   usage.total_tokens == 192,
               "Anthropic message_delta preserves input_tokens and updates total");

  /* 2. OpenAI Chat / Compat: delta.content, finish_reason, trailing usage. */
  spec = llm_kind_find("openai_chat");
  memset(&usage, 0, sizeof(usage));
  stop[0] = '\0';
  rc |= expect(spec && spec->extract_sse_event(
                   "",
                   "{\"choices\":[{\"index\":0,\"delta\":{\"content\":\"ok\"},"
                   "\"finish_reason\":null}],\"usage\":null}",
                   &ev) == 1 &&
                   strcmp(delta, "ok") == 0,
               "OpenAI Chat delta.content extracts");
  rc |= expect(spec->extract_sse_event(
                   "",
                   "{\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}",
                   &ev) == 0 &&
                   strcmp(stop, "stop") == 0,
               "OpenAI Chat finish_reason extracts");
  rc |= expect(spec->extract_sse_event(
                   "",
                   "{\"choices\":[],\"usage\":{\"prompt_tokens\":80,"
                   "\"completion_tokens\":12,\"total_tokens\":92,"
                   "\"prompt_tokens_details\":{\"cached_tokens\":32}}}",
                   &ev) == 0 &&
                   usage.input_tokens == 80 && usage.output_tokens == 12 &&
                   usage.total_tokens == 92 &&
                   usage.provider_cached_input_tokens_reported &&
                   usage.provider_cached_input_tokens == 32,
               "OpenAI Chat trailing usage chunk extracts cached_tokens");

  /* 3. OpenAI Responses: output_text.delta and response.completed. */
  spec = llm_kind_find("openai_responses");
  memset(&usage, 0, sizeof(usage));
  stop[0] = '\0';
  rc |= expect(spec && spec->extract_sse_event(
                   "response.output_text.delta",
                   "{\"type\":\"response.output_text.delta\",\"delta\":\"yo\"}",
                   &ev) == 1 &&
                   strcmp(delta, "yo") == 0,
               "OpenAI Responses delta extracts");
  rc |= expect(spec->extract_sse_event(
                   "response.completed",
                   "{\"type\":\"response.completed\",\"response\":{"
                   "\"status\":\"completed\",\"usage\":{\"input_tokens\":50,"
                   "\"output_tokens\":9,\"input_tokens_details\":{\"cached_tokens\":10}}}}",
                   &ev) == 0 &&
                   strcmp(stop, "completed") == 0 &&
                   usage.input_tokens == 50 && usage.output_tokens == 9 &&
                   usage.total_tokens == 59 &&
                   usage.provider_cached_input_tokens == 10,
               "OpenAI Responses completion extracts status and usage");

  /* 4. Gemini: thought skipped, text delta + usageMetadata + finishReason. */
  spec = llm_kind_find("gemini_key");
  memset(&usage, 0, sizeof(usage));
  stop[0] = '\0';
  rc |= expect(spec && spec->extract_sse_event(
                   "",
                   "{\"candidates\":[{\"content\":{\"parts\":["
                   "{\"thought\":true,\"text\":\"plan\"}]}}]}",
                   &ev) == 0,
               "Gemini SSE thought part is skipped");
  rc |= expect(spec->extract_sse_event(
                   "",
                   "{\"candidates\":[{\"content\":{\"parts\":["
                   "{\"text\":\"gem\"}]},\"finishReason\":\"STOP\"}],"
                   "\"usageMetadata\":{\"promptTokenCount\":40,"
                   "\"candidatesTokenCount\":7,\"thoughtsTokenCount\":3,"
                   "\"totalTokenCount\":50}}",
                   &ev) == 1 &&
                   strcmp(delta, "gem") == 0 && strcmp(stop, "STOP") == 0 &&
                   usage.input_tokens == 40 && usage.output_tokens == 10 &&
                   usage.total_tokens == 50,
               "Gemini SSE extracts text, finishReason, and thinking usage");
  llm_tool_calls_free(&tcalls);
  return rc;
}

int llm_native_tool_call_extractors_normalize_all_four_providers(void) {
  LlmToolCallList list;
  char out[1024];
  int rc = 0;

  /* 1. Anthropic tool_use after thinking block + task_update wire mapping. */
  memset(&list, 0, sizeof(list));
  rc |= expect(llm_extract_anthropic_tool_calls(
                   "{\"content\":[{\"type\":\"thinking\",\"thinking\":\"...\"},"
                   "{\"type\":\"tool_use\",\"id\":\"tu_1\",\"name\":\"read_file\","
                   "\"input\":{\"op\":\"start\",\"path\":\"a.txt\"}},"
                   "{\"type\":\"tool_use\",\"id\":\"tu_2\",\"name\":\"task_update\","
                   "\"input\":{\"task_id\":\"t1\",\"state\":\"completed\"}}]}",
                   &list) == 2,
               "Anthropic extracts both tool_use blocks");
  rc |= expect(llm_tool_calls_to_json(&list, out, sizeof(out)) == 0 &&
                   strcmp(out, "{\"calls\":[{\"name\":\"read_file\",\"args\":{\"op\":\"start\",\"path\":\"a.txt\"}},"
                               "{\"name\":\"task.update\",\"args\":{\"task_id\":\"t1\",\"state\":\"completed\"}}]}") == 0,
               "Anthropic tool calls normalize with task_update -> task.update");
  llm_tool_calls_free(&list);

  /* 2. OpenAI Chat tool_calls with JSON-string arguments. */
  memset(&list, 0, sizeof(list));
  rc |= expect(llm_extract_openai_compat_tool_calls(
                   "{\"choices\":[{\"message\":{\"role\":\"assistant\",\"content\":null,"
                   "\"tool_calls\":[{\"id\":\"c1\",\"type\":\"function\","
                   "\"function\":{\"name\":\"bash\",\"arguments\":\"{\\\"op\\\":\\\"start\\\",\\\"cmd\\\":\\\"ls\\\"}\"}}]}}]}",
                   &list) == 1,
               "OpenAI Chat extracts tool_calls");
  rc |= expect(llm_tool_calls_to_json(&list, out, sizeof(out)) == 0 &&
                   strcmp(out, "{\"calls\":[{\"name\":\"bash\",\"args\":{\"op\":\"start\",\"cmd\":\"ls\"}}]}") == 0,
               "OpenAI Chat tool calls normalize");
  llm_tool_calls_free(&list);

  /* 3. OpenAI Responses function_call after reasoning item. */
  memset(&list, 0, sizeof(list));
  rc |= expect(llm_extract_openai_responses_tool_calls(
                   "{\"output\":[{\"type\":\"reasoning\",\"summary\":[]},"
                   "{\"type\":\"function_call\",\"call_id\":\"fc_1\",\"name\":\"action_list\","
                   "\"arguments\":\"{\\\"op\\\":\\\"start\\\",\\\"name\\\":\\\"gcal\\\"}\"}]}",
                   &list) == 1,
               "OpenAI Responses extracts function_call");
  rc |= expect(llm_tool_calls_to_json(&list, out, sizeof(out)) == 0 &&
                   strcmp(out, "{\"calls\":[{\"name\":\"action_list\",\"args\":{\"op\":\"start\",\"name\":\"gcal\"}}]}") == 0,
               "OpenAI Responses function_call normalizes");
  llm_tool_calls_free(&list);

  /* 4. Gemini functionCall after thought part. */
  memset(&list, 0, sizeof(list));
  rc |= expect(llm_extract_gemini_tool_calls(
                   "{\"candidates\":[{\"content\":{\"parts\":["
                   "{\"thought\":true,\"text\":\"check file\"},"
                   "{\"functionCall\":{\"name\":\"read_file\",\"args\":{\"op\":\"start\",\"path\":\"x.c\"}}}]}}]}",
                   &list) == 1,
               "Gemini extracts functionCall skipping thought");
  rc |= expect(llm_tool_calls_to_json(&list, out, sizeof(out)) == 0 &&
                   strcmp(out, "{\"calls\":[{\"name\":\"read_file\",\"args\":{\"op\":\"start\",\"path\":\"x.c\"}}]}") == 0,
               "Gemini functionCall normalizes");
  llm_tool_calls_free(&list);

  /* 5. Plain assistant reply wraps cleanly into message call. */
  rc |= expect(llm_plain_text_to_message_call("Line 1\n\"quoted\"", out, sizeof(out)) == 0 &&
                   strcmp(out, "{\"calls\":[{\"name\":\"message\",\"args\":{\"message\":\"Line 1\\n\\\"quoted\\\"\"}}]}") == 0,
               "plain assistant text wraps into canonical message call");
  return rc;
}
