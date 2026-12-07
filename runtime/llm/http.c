/* HTTP provider for runtime/llm/. Uses libcurl easy mode (blocking).
 *
 * This blocking code only ever runs inside an LLM agent-job
 * subprocess, never inline in the gateway reactor. The reactor sees a pid
 * + two pipes; this file's blocking is invisible to it.
 *
 * v1 supports Anthropic Messages, OpenAI-compatible Chat Completions,
 * OpenAI-compatible Responses, and Gemini generateContent. */

#include "llm.h"
#include "extract.h"
#include "kind.h"
#include "stream.h"

#include "../secure/auth.h"
#include "../support/fsutil.h"
#include "../support/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int llm_http_should_stream(const char *provider_kind) {
  const LlmKindSpec *spec = llm_kind_find(provider_kind);
  const char *disabled = getenv("FCLAW_DISABLE_LLM_STREAM");
  if (!spec || !spec->supports_streaming) return 0;
  if (!llm_progress_fd_available()) return 0;
  if (disabled && strcmp(disabled, "0") != 0) return 0;
  return 1;
}

#ifdef FCLAW_HAVE_LIBCURL
#include <curl/curl.h>

typedef struct {
  char *buf;
  size_t cap;
  size_t used;
} HttpResponseBuf;

/* The persisted raw-response slot is LLM_RESP_MAX bytes. Refuse an
 * oversized body instead of allocating without bound and silently losing
 * the tail needed to normalize or audit the response. */
#define LLM_HTTP_RESPONSE_CAP (LLM_RESP_MAX - 1)

/* §5.E: transport/provider errors worth a bounded retry — timeouts,
 * connection drops, truncated streams, and the standard "try again"
 * HTTP statuses. A non-retryable 4xx (bad request, auth) or a clean
 * parse failure fails fast as before. This runs in the LLM child
 * process, not the reactor, so a blocking backoff sleep is fine
 * (Principle #3 is about reactor callbacks, not subprocesses). */
/* Failures that end before any request byte leaves this process: the
 * provider cannot have seen the request, so a token reservation made for
 * it can be returned. Everything else (timeouts, resets, any HTTP status)
 * leaves the outcome unknown from here, except a definite refusal (see
 * llm_http_definite_refusal). */
static int llm_http_never_dispatched(CURLcode rc) {
  return rc == CURLE_COULDNT_RESOLVE_PROXY ||
         rc == CURLE_COULDNT_RESOLVE_HOST ||
         rc == CURLE_COULDNT_CONNECT ||
         rc == CURLE_SSL_CONNECT_ERROR ||
         rc == CURLE_PEER_FAILED_VERIFICATION ||
         rc == CURLE_URL_MALFORMAT ||
         rc == CURLE_UNSUPPORTED_PROTOCOL;
}

/* Statuses a provider returns when it rejects a request outright, before
 * any model work: malformed body, bad credentials, no access, unknown
 * model or route, oversized payload, unprocessable parameters. 408, 429,
 * and 5xx are not refusals — the provider may have started (and billed)
 * the work. */
static int llm_http_definite_refusal(long http_status) {
  return http_status == 400 || http_status == 401 || http_status == 403 ||
         http_status == 404 || http_status == 413 || http_status == 422;
}

static int llm_http_retryable(CURLcode rc, long http_status) {
  if (rc == CURLE_OPERATION_TIMEDOUT || rc == CURLE_COULDNT_CONNECT ||
      rc == CURLE_RECV_ERROR || rc == CURLE_SEND_ERROR ||
      rc == CURLE_GOT_NOTHING || rc == CURLE_PARTIAL_FILE)
    return 1;
  if (rc == CURLE_OK &&
      (http_status == 429 || http_status == 500 || http_status == 502 ||
       http_status == 503 || http_status == 504))
    return 1;
  return 0;
}

/* Retry budget vs the caller's budget.
 *
 * The agent job is SIGTERM'd at RT_AGENT_TIMEOUT_MS_DEFAULT. Everything
 * this layer does happens inside that, so the worst case here --
 * (1 + retries) attempts plus the backoff between them -- must fit, with
 * room left for the agent's own input/output work. It did not: a 90s
 * per-attempt cap with 3 retries is 363s against a 120s budget, so a call
 * that hung was aborted at 90s, waited 500ms, started its retry, and was
 * killed mid-flight at 120s. The retry could never finish, and the user
 * got a bare agent_timeout with nothing written.
 *
 * The cap is sized from measured behaviour, not guessed: across observed
 * gemini-3-flash-preview traffic the successful calls were p50 5.2s, p90
 * 19.3s, with nothing at all between 20s and 95s. The apparent 95-100s
 * "slow" calls were hangs already rescued by a retry. So a hang is a
 * hang -- cap the attempt well above the real tail and let the retry do
 * the work it was always meant to do. */
#define LLM_HTTP_ATTEMPT_TIMEOUT_S 25
#define LLM_HTTP_MAX_RETRIES_DEFAULT 3
/* 500 + 1000 + 2000, the backoff for three retries. */
#define LLM_HTTP_BACKOFF_TOTAL_MS 3500
/* Leave the agent room to read its input and write its artifacts. */
#define LLM_HTTP_AGENT_RESERVE_MS 10000

#define LLM_HTTP_WORST_CASE_MS(retries) \
  (((retries) + 1) * LLM_HTTP_ATTEMPT_TIMEOUT_S * 1000 + LLM_HTTP_BACKOFF_TOTAL_MS)

_Static_assert(LLM_HTTP_WORST_CASE_MS(LLM_HTTP_MAX_RETRIES_DEFAULT) +
                   LLM_HTTP_AGENT_RESERVE_MS <=
                       LLM_AGENT_JOB_BUDGET_MS,
               "llm http retry budget must fit inside the agent job budget "
               "(RT_AGENT_TIMEOUT_MS_DEFAULT); otherwise a retry is killed "
               "mid-flight and the caller sees only agent_timeout");
_Static_assert(LLM_MEDIA_DOWNLOAD_BUDGET_MS +
                   LLM_HTTP_WORST_CASE_MS(LLM_HTTP_MEDIA_RETRY_CAP) +
                   LLM_HTTP_AGENT_RESERVE_MS <=
                       LLM_AGENT_JOB_BUDGET_MS,
               "media download and provider retry budgets must fit inside "
               "the owning agent job");

/* Worst case for a given attempt timeout, mirroring
 * LLM_HTTP_WORST_CASE_MS but usable with the env-overridden timeout. */
static int llm_http_worst_case_ms(int retries, int attempt_timeout_s) {
  return (retries + 1) * attempt_timeout_s * 1000 + LLM_HTTP_BACKOFF_TOTAL_MS;
}

/* The measured 25s cap fits hosted providers; a local model (LM Studio,
 * vLLM, ollama) legitimately needs longer per attempt on modest
 * hardware. FCLAW_LLM_ATTEMPT_TIMEOUT_S raises it; the clamps below
 * shed retries first and then the timeout itself so no override can
 * reintroduce the killed-mid-retry defect the constants exist to
 * prevent. */
static int llm_http_requested_attempt_timeout_s(void) {
  int t = LLM_HTTP_ATTEMPT_TIMEOUT_S;
  const char *e = getenv("FCLAW_LLM_ATTEMPT_TIMEOUT_S");
  if (e && *e) {
    int requested = atoi(e);
    if (requested >= 5 && requested <= 600) t = requested;
  }
  return t;
}

int llm_http_effective_max_retries(void) {
  int t = llm_http_requested_attempt_timeout_s();
  int v = LLM_HTTP_MAX_RETRIES_DEFAULT;
  const char *e = getenv("FCLAW_LLM_MAX_RETRIES");
  if (e && *e) {
    int requested = atoi(e);
    if (requested >= 0 && requested <= 10) v = requested;
  }
  /* An override must not be able to reintroduce the defect. Clamp until
   * the worst case fits the agent budget again. */
  while (v > 0 &&
         llm_http_worst_case_ms(v, t) + LLM_HTTP_AGENT_RESERVE_MS >
             LLM_AGENT_JOB_BUDGET_MS)
    v--;
  return v;
}

int llm_http_effective_attempt_timeout_s(void) {
  int t = llm_http_requested_attempt_timeout_s();
  if (llm_http_worst_case_ms(0, t) + LLM_HTTP_AGENT_RESERVE_MS >
      LLM_AGENT_JOB_BUDGET_MS)
    t = (LLM_AGENT_JOB_BUDGET_MS - LLM_HTTP_AGENT_RESERVE_MS -
         LLM_HTTP_BACKOFF_TOTAL_MS) / 1000;
  return t;
}

static int append_http_header(struct curl_slist **headers,
                              const char *value) {
  struct curl_slist *appended;
  if (!headers || !value) return -1;
  appended = curl_slist_append(*headers, value);
  if (!appended) return -1;
  *headers = appended;
  return 0;
}

static size_t write_cb(void *ptr, size_t size, size_t nmemb, void *userdata) {
  HttpResponseBuf *r = (HttpResponseBuf *)userdata;
  size_t want = size * nmemb;
  if (want > LLM_HTTP_RESPONSE_CAP ||
      r->used > LLM_HTTP_RESPONSE_CAP - want)
    return 0;
  if (r->used + want + 1 > r->cap) {
    size_t newcap = r->cap ? r->cap * 2 : 8192;
    while (newcap < r->used + want + 1) newcap *= 2;
    char *nb = (char *)realloc(r->buf, newcap);
    if (!nb) return 0;
    r->buf = nb;
    r->cap = newcap;
  }
  memcpy(r->buf + r->used, ptr, want);
  r->used += want;
  r->buf[r->used] = '\0';
  return want;
}

static void copy_raw(const char *src, char *out, size_t out_len) {
  if (!out || out_len == 0) return;
  if (!src) src = "";
  snprintf(out, out_len, "%s", src);
}

typedef struct {
  const LlmKindSpec *spec;
  HttpResponseBuf raw;
  char line[LLM_RESP_MAX];
  size_t line_len;
  char event_name[LLM_ID_MAX];
  char model_text[LLM_RESP_MAX];
  size_t model_len;
  char stop_reason[LLM_ID_MAX];
  LlmMessageStream *decoder;
  LlmMessageStream *tool_msg_decoder;
  LlmToolCallList tool_calls;
  int active_tool_index;
  int allow_text_message;
  int plain_mode; /* 0=undecided, 1=plain text streaming, -1=JSON envelope */
  size_t plain_emitted;
  LlmUsage *usage;
  int saw_sse_data;
  int failed;
} LlmSseState;

static int sse_emit_plain_chunks(LlmSseState *s, const char *text, size_t len) {
  size_t pos = 0U;
  while (pos < len) {
    size_t take = len - pos;
    if (take > 512U) take = 512U;
    while (take > 0U &&
           (((unsigned char)text[pos + take] & 0xc0U) == 0x80U))
      take--;
    if (take == 0U) return -1;
    if (llm_progress_fd_sink(text + pos, take, NULL) < 0) return -1;
    s->plain_emitted += take;
    pos += take;
  }
  return 0;
}

static size_t sse_total_emitted(const LlmSseState *s) {
  if (!s) return 0U;
  return llm_message_stream_emitted(s->decoder) +
         llm_message_stream_emitted(s->tool_msg_decoder) +
         s->plain_emitted;
}

static int sse_process_line(LlmSseState *s) {
  char *payload;
  char delta[LLM_RESP_MAX];
  char tool_msg_frag[LLM_RESP_MAX];
  LlmSseEventOut ev_out;
  int delta_rc;
  size_t len;
  if (!s || !s->spec || !s->spec->extract_sse_event) return -1;
  s->line[s->line_len] = '\0';
  while (s->line_len > 0 &&
         (s->line[s->line_len - 1] == '\r' ||
          s->line[s->line_len - 1] == '\n'))
    s->line[--s->line_len] = '\0';
  if (s->line_len == 0) {
    s->event_name[0] = '\0';
    return 0;
  }
  if (s->line[0] == ':') return 0;
  if (strncmp(s->line, "event:", 6) == 0) {
    char *ev = s->line + 6;
    while (*ev == ' ' || *ev == '\t') ev++;
    snprintf(s->event_name, sizeof(s->event_name), "%s", ev);
    return 0;
  }
  if (strncmp(s->line, "data:", 5) != 0) return 0;
  payload = s->line + 5;
  while (*payload == ' ' || *payload == '\t') payload++;
  if (!*payload || strcmp(payload, "[DONE]") == 0) return 0;
  s->saw_sse_data = 1;
  delta[0] = '\0';
  tool_msg_frag[0] = '\0';
  memset(&ev_out, 0, sizeof(ev_out));
  ev_out.text_delta = delta;
  ev_out.text_delta_cap = sizeof(delta);
  ev_out.tool_msg_json_delta = tool_msg_frag;
  ev_out.tool_msg_json_cap = sizeof(tool_msg_frag);
  ev_out.stop_reason = s->stop_reason;
  ev_out.stop_reason_cap = sizeof(s->stop_reason);
  ev_out.usage = s->usage;
  ev_out.tool_calls = &s->tool_calls;
  ev_out.active_tool_index = s->active_tool_index;

  delta_rc = s->spec->extract_sse_event(s->event_name, payload, &ev_out);
  s->active_tool_index = ev_out.active_tool_index;
  if (delta_rc < 0) return -1;
  if (tool_msg_frag[0] && s->tool_msg_decoder) {
    if (llm_message_stream_feed(s->tool_msg_decoder, tool_msg_frag,
                                strlen(tool_msg_frag)) != 0)
      return -1;
  }
  if (delta_rc == 0) return 0;
  len = strlen(delta);
  if (s->model_len + len + 1 > sizeof(s->model_text)) return -1;
  memcpy(s->model_text + s->model_len, delta, len);
  s->model_len += len;
  s->model_text[s->model_len] = '\0';
  if (s->allow_text_message && s->tool_calls.count == 0U && s->plain_mode == 0) {
    const char *p = s->model_text;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p) s->plain_mode = (*p == '{') ? -1 : 1;
  }
  if (s->plain_mode == 1) {
    if (s->plain_emitted < s->model_len) {
      if (sse_emit_plain_chunks(s, s->model_text + s->plain_emitted,
                                s->model_len - s->plain_emitted) != 0)
        return -1;
    }
  } else if (s->decoder &&
             llm_message_stream_feed(s->decoder, delta, len) != 0) {
    return -1;
  }
  return 0;
}

static size_t sse_write_cb(void *ptr, size_t size, size_t nmemb,
                           void *userdata) {
  LlmSseState *s = (LlmSseState *)userdata;
  const char *bytes = (const char *)ptr;
  size_t want = size * nmemb;
  size_t i = 0;
  if (!s || s->failed) return 0;
  if (want > LLM_HTTP_RESPONSE_CAP ||
      s->raw.used > LLM_HTTP_RESPONSE_CAP - want) {
    s->failed = 1;
    return 0;
  }
  if (s->raw.used + want + 1 > s->raw.cap) {
    size_t newcap = s->raw.cap ? s->raw.cap * 2 : 8192;
    char *nb;
    while (newcap < s->raw.used + want + 1) newcap *= 2;
    nb = (char *)realloc(s->raw.buf, newcap);
    if (!nb) { s->failed = 1; return 0; }
    s->raw.buf = nb;
    s->raw.cap = newcap;
  }
  memcpy(s->raw.buf + s->raw.used, bytes, want);
  s->raw.used += want;
  s->raw.buf[s->raw.used] = '\0';
  while (i < want) {
    const char *nl = memchr(bytes + i, '\n', want - i);
    size_t part = nl ? (size_t)(nl - (bytes + i)) : want - i;
    if (s->line_len + part + 1 > sizeof(s->line)) {
      s->failed = 1;
      return 0;
    }
    memcpy(s->line + s->line_len, bytes + i, part);
    s->line_len += part;
    if (!nl) break;
    if (sse_process_line(s) != 0) {
      s->failed = 1;
      return 0;
    }
    s->line_len = 0;
    i += part + 1;
  }
  return want;
}

static int sse_reset(LlmSseState *s) {
  if (!s) return -1;
  free(s->raw.buf);
  s->raw.buf = NULL;
  s->raw.cap = s->raw.used = 0;
  s->line_len = 0;
  s->event_name[0] = '\0';
  s->model_len = 0;
  s->model_text[0] = '\0';
  s->stop_reason[0] = '\0';
  s->saw_sse_data = 0;
  s->failed = 0;
  s->active_tool_index = 0;
  s->plain_mode = 0;
  s->plain_emitted = 0U;
  llm_tool_calls_free(&s->tool_calls);
  if (s->decoder) llm_message_stream_destroy(s->decoder);
  if (s->tool_msg_decoder) llm_message_stream_destroy(s->tool_msg_decoder);
  s->decoder = llm_message_stream_create(llm_progress_fd_sink, NULL);
  s->tool_msg_decoder = llm_message_stream_create(llm_progress_fd_sink, NULL);
  if (!s->decoder || !s->tool_msg_decoder) return -1;
  if (s->usage) {
    s->usage->input_tokens = 0;
    s->usage->output_tokens = 0;
    s->usage->total_tokens = 0;
    s->usage->provider_cached_input_tokens = 0;
    s->usage->provider_cached_input_tokens_reported = 0;
    s->usage->provider_cache_creation_input_tokens = 0;
    s->usage->provider_cache_creation_input_tokens_reported = 0;
  }
  return 0;
}

static void sse_free(LlmSseState *s) {
  if (!s) return;
  llm_message_stream_destroy(s->decoder);
  llm_message_stream_destroy(s->tool_msg_decoder);
  llm_tool_calls_free(&s->tool_calls);
  free(s->raw.buf);
  free(s);
}

static int sse_finish(LlmSseState *s) {
  if (!s || s->failed) return -1;
  if (s->line_len > 0) {
    if (sse_process_line(s) != 0) return -1;
    s->line_len = 0;
  }
  if (s->tool_calls.count > 0U || s->model_len > 0U) return 0;
  /* Compatibility fallback for local/proxy OpenAI-compat servers that ignore
   * stream:true and return a single JSON response with HTTP 200. */
  if (!s->saw_sse_data && s->raw.buf && s->raw.used > 0 && s->spec) {
    if (s->usage && s->spec->extract_usage)
      s->spec->extract_usage(s->raw.buf, s->usage);
    if (s->spec->extract_tool_calls &&
        s->spec->extract_tool_calls(s->raw.buf, &s->tool_calls) > 0)
      return 0;
    if (s->spec->extract_text &&
        s->spec->extract_text(s->raw.buf, s->model_text,
                              sizeof(s->model_text)) == 0) {
      s->model_len = strlen(s->model_text);
      return s->model_len > 0 ? 0 : -1;
    }
  }
  return -1;
}

int llm_http_call(const LlmProfile *profile, const LlmProvider *provider,
                  const char *request_body, size_t request_body_len,
                  int streaming,
                  int allow_text_message,
                  int retry_cap,
                  char *response_out, size_t response_out_len,
                  char *raw_response_out, size_t raw_response_out_len,
                  LlmUsage *usage_out) {
  const LlmKindSpec *spec;
  CURL *curl;
  CURLcode rc;
  struct curl_slist *headers = NULL;
  char auth_header[8192];
  char request_url[LLM_PATH_MAX + LLM_NAME_MAX + 64];
  HttpResponseBuf resp = {NULL, 0, 0};
  LlmSseState *sse = NULL;
  long http_status = 0;
  int return_code = -1;

  if (!profile || !provider || !provider->url[0] || !request_body ||
      !response_out)
    return -1;
  response_out[0] = '\0';
  spec = llm_kind_find(provider->kind);
  if (!spec || !spec->is_http || !spec->build_url || !spec->extract_text) {
    fprintf(stderr, "llm/http: unsupported provider kind '%s'\n", provider->kind);
    return -1;
  }

  auth_header[0] = '\0';
  if (provider->auth_endpoint[0] &&
      auth_build_header_with_env(provider->auth_endpoint, provider->auth_env,
                                 auth_header, sizeof(auth_header)) != 0) {
    fprintf(stderr, "llm/http: failed to resolve auth for endpoint %s\n", provider->auth_endpoint);
    return -1;
  }
  streaming = streaming && spec->supports_streaming && spec->extract_sse_event != NULL;
  if (spec->build_url(profile, provider, streaming,
                      request_url, sizeof(request_url)) != 0) {
    fprintf(stderr, "llm/http: request URL too large\n");
    return -1;
  }
  return_code = -1;

  curl = curl_easy_init();
  if (!curl) return -1;
  if (streaming) {
    sse = (LlmSseState *)calloc(1, sizeof(LlmSseState));
    if (!sse) {
      curl_easy_cleanup(curl);
      return -1;
    }
    sse->spec = spec;
    sse->usage = usage_out;
    sse->allow_text_message = allow_text_message;
    if (sse_reset(sse) != 0) {
      sse_free(sse);
      curl_easy_cleanup(curl);
      return -1;
    }
  }
  if (append_http_header(&headers, "Content-Type: application/json") != 0 ||
      (spec->extra_header &&
       append_http_header(&headers, spec->extra_header) != 0) ||
      (streaming &&
       append_http_header(&headers, "Accept: text/event-stream") != 0) ||
      (auth_header[0] &&
       append_http_header(&headers, auth_header) != 0)) {
    fprintf(stderr, "llm/http: failed to allocate request headers\n");
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    sse_free(sse);
    return -1;
  }

  curl_easy_setopt(curl, CURLOPT_URL, request_url);
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl, CURLOPT_POST, 1L);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request_body);
  curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE,
                   (curl_off_t)request_body_len);
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION,
                   streaming ? sse_write_cb : write_cb);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA,
                   streaming ? (void *)sse : (void *)&resp);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT,
                   (long)llm_http_effective_attempt_timeout_s());

  {
    int max_retries = llm_http_effective_max_retries();
    int attempt = 0;
    int ambiguous_attempt = 0;
    if (retry_cap >= 0 && max_retries > retry_cap)
      max_retries = retry_cap;
    for (;;) {
      if (streaming) {
        if (attempt > 0 && sse_reset(sse) != 0) {
          rc = CURLE_OUT_OF_MEMORY;
          break;
        }
      } else {
        free(resp.buf);
        resp.buf = NULL;
        resp.used = resp.cap = 0;
      }
      http_status = 0;
      rc = curl_easy_perform(curl);
      curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
      if (usage_out && !llm_http_never_dispatched(rc))
        usage_out->request_dispatched = 1;
      if (rc == CURLE_OK && http_status >= 200 && http_status < 300) break;
      if (usage_out)
        usage_out->request_refused =
            !ambiguous_attempt && rc == CURLE_OK &&
            llm_http_definite_refusal(http_status);
      if (!llm_http_never_dispatched(rc) &&
          !(rc == CURLE_OK && llm_http_definite_refusal(http_status)))
        ambiguous_attempt = 1;
      if (attempt < max_retries && llm_http_retryable(rc, http_status) &&
          (!streaming || sse_total_emitted(sse) == 0U)) {
        unsigned ms = 500u << attempt; /* 500, 1000, 2000, ... */
        fprintf(stderr,
                "llm/http: transient failure (curl=%s http=%ld), retry %d/%d in %ums\n",
                curl_easy_strerror(rc), http_status, attempt + 1, max_retries, ms);
        usleep((useconds_t)ms * 1000u);
        attempt++;
        continue;
      }
      break;
    }
  }
  curl_slist_free_all(headers);
  curl_easy_cleanup(curl);

  if (rc != CURLE_OK) {
    fprintf(stderr, "llm/http: curl_easy_perform failed: %s\n", curl_easy_strerror(rc));
    free(resp.buf);
    sse_free(sse);
    return -1;
  }
  if (http_status < 200 || http_status >= 300) {
    const char *raw = streaming
        ? (sse->raw.buf ? sse->raw.buf : "")
        : (resp.buf ? resp.buf : "");
    fprintf(stderr, "llm/http: HTTP %ld response: %.500s\n", http_status, raw);
    copy_raw(raw, raw_response_out, raw_response_out_len);
    free(resp.buf);
    sse_free(sse);
    return -1;
  }
  {
    char model_text[LLM_RESP_MAX];
    LlmToolCallList nonstream_calls;
    const LlmToolCallList *tool_calls = NULL;
    const char *raw = streaming
        ? (sse->raw.buf ? sse->raw.buf : "")
        : (resp.buf ? resp.buf : "");
    int extract_rc = -1;
    memset(&nonstream_calls, 0, sizeof(nonstream_calls));
    model_text[0] = '\0';
    copy_raw(raw, raw_response_out, raw_response_out_len);
    if (streaming) {
      extract_rc = sse_finish(sse);
      if (extract_rc == 0) {
        if (sse->tool_calls.count > 0U)
          tool_calls = &sse->tool_calls;
        if (sse->model_len > 0U)
          snprintf(model_text, sizeof(model_text), "%s", sse->model_text);
      }
    } else {
      if (spec->extract_usage) spec->extract_usage(raw, usage_out);
      if (spec->extract_tool_calls) {
        int ncalls = spec->extract_tool_calls(raw, &nonstream_calls);
        if (ncalls > 0) {
          tool_calls = &nonstream_calls;
          extract_rc = 0;
        } else if (ncalls < 0) {
          extract_rc = -1;
        }
      }
      if (!tool_calls &&
          spec->extract_text(raw, model_text, sizeof(model_text)) == 0)
        extract_rc = 0;
    }
    if (extract_rc != 0) {
      char stop_reason[LLM_ID_MAX] = "";
      if (streaming && sse->stop_reason[0])
        snprintf(stop_reason, sizeof(stop_reason), "%s", sse->stop_reason);
      else
        llm_extract_stop_reason(provider->kind, raw, stop_reason, sizeof(stop_reason));
      fprintf(stderr, "llm/http: could not extract model text or tool calls from response"
                      " (kind=%s stop_reason=%s)\n",
              provider->kind, stop_reason[0] ? stop_reason : "unknown");
      llm_tool_calls_free(&nonstream_calls);
      free(resp.buf);
      sse_free(sse);
      return -1;
    }
    if (tool_calls && tool_calls->count > 0U) {
      return_code = llm_tool_calls_to_json(tool_calls, response_out,
                                           response_out_len);
      if (return_code == LLM_ERR_MODEL_OUTPUT_TOO_LARGE)
        fprintf(stderr, "llm/normalize: model_output_too_large\n");
    } else {
      return_code = llm_normalize_response_text(model_text, response_out,
                                                response_out_len, usage_out);
      if (return_code != 0 &&
          return_code != LLM_ERR_MODEL_OUTPUT_TOO_LARGE &&
          allow_text_message && model_text[0]) {
        return_code = llm_plain_text_to_message_call(model_text, response_out,
                                                     response_out_len);
      }
      if (return_code == LLM_ERR_MODEL_OUTPUT_TOO_LARGE)
        fprintf(stderr, "llm/normalize: model_output_too_large\n");
    }
    llm_tool_calls_free(&nonstream_calls);
  }
  free(resp.buf);
  sse_free(sse);
  return return_code;
}

#else /* !FCLAW_HAVE_LIBCURL */

int llm_http_call(const LlmProfile *profile, const LlmProvider *provider,
                  const char *request_body, size_t request_body_len,
                  int streaming,
                  int allow_text_message,
                  int retry_cap,
                  char *response_out, size_t response_out_len,
                  char *raw_response_out, size_t raw_response_out_len,
                  LlmUsage *usage_out) {
  (void)profile; (void)provider; (void)request_body; (void)request_body_len;
  (void)streaming; (void)allow_text_message; (void)retry_cap;
  (void)raw_response_out; (void)raw_response_out_len;
  (void)usage_out;
  if (response_out && response_out_len > 0) response_out[0] = '\0';
  fprintf(stderr, "llm/http: libcurl not compiled in — rebuild with -DFCLAW_HAVE_LIBCURL -lcurl\n");
  return -1;
}

#endif
