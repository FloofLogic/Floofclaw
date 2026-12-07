#!/usr/bin/env bash
# Live web search as a FloofClaw managed operation.
#
# Supported backends (selected by WEB_SEARCH_PROVIDER or auto-detected in order):
#   1. brave   — Brave Search API (secret: action:web_search:brave_api_key)
#   2. tavily  — Tavily Search API (secret: action:web_search:tavily_api_key)
#   3. searxng — Self-hosted SearXNG (config: actions.web_search.searxng_url)
#   4. gemini  — Gemini Google Search Grounding (secret: action:web_search:gemini_api_key)
#
# Secrets come strictly from the kernel's private FCLAW_SECRET_FD broker and are
# passed to curl via a mode-0600 temporary header config file (never argv).
# Output JSON is strictly bounded below RT_LARGE (4096 bytes).
set -euo pipefail

TMP_DIR=""
cleanup() {
  if [ -n "${TMP_DIR:-}" ] && [ -d "$TMP_DIR" ]; then
    rm -rf -- "$TMP_DIR"
  fi
  return 0
}
trap cleanup EXIT

emit_error() {
  local code="$1" msg="$2"
  msg="${msg:0:1200}"
  jq -cn --arg code "$code" --arg msg "$msg" \
    '{events:[],result:{},error:{code:$code,message:$msg}}'
  exit 1
}

command -v jq >/dev/null 2>&1 || emit_error MISSING_TOOL "web_search requires jq."
command -v curl >/dev/null 2>&1 || emit_error MISSING_TOOL "web_search requires curl."

input="$(cat)"
jq -e 'type=="object" and (.args|type=="object")' >/dev/null 2>&1 <<<"$input" ||
  emit_error BAD_ARGS "Expected a FloofClaw action input envelope."

args="$(jq -c '.args' <<<"$input")"
request_id="$(jq -r '.request_id // "request"' <<<"$input" | tr -cd '[:alnum:]_-')"
[ -n "$request_id" ] || request_id="request"
handle="websrch_${request_id:0:64}"

op="$(jq -r '.op // ""' <<<"$args")"
[ "$op" = "start" ] || emit_error BAD_ARGS "op must be 'start'."

query="$(jq -r '.query // ""' <<<"$args")"
query="$(printf '%s' "$query" | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')"
[ -n "$query" ] || emit_error BAD_ARGS "args.query must be a non-empty string."
[ "${#query}" -le 512 ] || emit_error BAD_ARGS "args.query exceeds 512 characters."

max_results="$(jq -r '.max_results // 5' <<<"$args")"
if ! [[ "$max_results" =~ ^[0-9]+$ ]] || [ "$max_results" -lt 1 ] || [ "$max_results" -gt 8 ]; then
  emit_error BAD_ARGS "args.max_results must be an integer between 1 and 8."
fi

SECRET_VALUE=""
secret_get() {
  local suffix="$1" header len
  SECRET_VALUE=""
  [ -n "${FCLAW_SECRET_FD:-}" ] || return 1
  printf 'GET %s\n' "$suffix" >&"$FCLAW_SECRET_FD" || return 1
  IFS= read -r header <&"$FCLAW_SECRET_FD" || return 1
  case "$header" in
    "NOT_FOUND") return 1 ;;
    VALUE\ *)
      len="${header#VALUE }"
      [[ "$len" =~ ^[0-9]+$ ]] || return 1
      [ "$len" -le 8192 ] || return 1
      if [ "$len" -gt 0 ]; then
        IFS= read -r -N "$len" SECRET_VALUE <&"$FCLAW_SECRET_FD" || return 1
      fi
      [ -n "$SECRET_VALUE" ]
      ;;
    *) return 1 ;;
  esac
}

TMP_DIR="$(mktemp -d "${TMPDIR:-/tmp}/fclaw-web-search.XXXXXX")"
chmod 700 "$TMP_DIR"
CURL_CFG="$TMP_DIR/curl.cfg"
RESP_FILE="$TMP_DIR/resp.json"
ERR_FILE="$TMP_DIR/curl.err"
umask 077

write_curl_header() {
  local key="$1" val="$2"
  # Strip CR/LF to prevent curl config injection.
  val="$(printf '%s' "$val" | tr -d '\r\n')"
  printf 'header = "%s: %s"\n' "$key" "$val" >>"$CURL_CFG"
}

req_provider="$(printf '%s' "${WEB_SEARCH_PROVIDER:-auto}" | tr '[:upper:]' '[:lower:]')"
searxng_url="${WEB_SEARCH_SEARXNG_URL:-}"
base_override="${WEB_SEARCH_BASE_URL:-}"
gemini_model="${WEB_SEARCH_GEMINI_MODEL:-gemini-2.5-flash}"

provider=""
api_key=""

select_provider() {
  case "$req_provider" in
    auto|"")
      if secret_get brave_api_key; then provider="brave"; api_key="$SECRET_VALUE"; return 0; fi
      if secret_get tavily_api_key; then provider="tavily"; api_key="$SECRET_VALUE"; return 0; fi
      if [ -n "$searxng_url" ]; then provider="searxng"; return 0; fi
      if secret_get gemini_api_key; then provider="gemini"; api_key="$SECRET_VALUE"; return 0; fi
      return 1
      ;;
    brave)
      secret_get brave_api_key || emit_error WEB_SEARCH_NOT_CONFIGURED \
        "web_search provider 'brave' requires secret action:web_search:brave_api_key (set with: fclaw auth set-stdin action:web_search:brave_api_key)."
      provider="brave"; api_key="$SECRET_VALUE"
      ;;
    tavily)
      secret_get tavily_api_key || emit_error WEB_SEARCH_NOT_CONFIGURED \
        "web_search provider 'tavily' requires secret action:web_search:tavily_api_key (set with: fclaw auth set-stdin action:web_search:tavily_api_key)."
      provider="tavily"; api_key="$SECRET_VALUE"
      ;;
    searxng)
      [ -n "$searxng_url" ] || emit_error WEB_SEARCH_NOT_CONFIGURED \
        "web_search provider 'searxng' requires config actions.web_search.searxng_url."
      provider="searxng"
      ;;
    gemini)
      secret_get gemini_api_key || emit_error WEB_SEARCH_NOT_CONFIGURED \
        "web_search provider 'gemini' requires secret action:web_search:gemini_api_key (set with: fclaw auth set-stdin action:web_search:gemini_api_key)."
      provider="gemini"; api_key="$SECRET_VALUE"
      ;;
    *)
      emit_error BAD_CONFIG "Unsupported WEB_SEARCH_PROVIDER '$req_provider' (use auto, brave, tavily, searxng, or gemini)."
      ;;
  esac
}

if ! select_provider; then
  emit_error WEB_SEARCH_NOT_CONFIGURED \
    "web_search has no configured backend. Set one with 'fclaw auth set-stdin action:web_search:brave_api_key' (or tavily_api_key / gemini_api_key), or configure actions.web_search.searxng_url."
fi

encoded_query="$(jq -rn --arg q "$query" '$q|@uri')"
timeout_s=22
if [[ "${FCLAW_ACTION_TIMEOUT_MS:-}" =~ ^[0-9]+$ ]] && [ "$FCLAW_ACTION_TIMEOUT_MS" -ge 5000 ]; then
  timeout_s=$(( (FCLAW_ACTION_TIMEOUT_MS / 1000) - 3 ))
  [ "$timeout_s" -gt 25 ] && timeout_s=25
fi

: >"$CURL_CFG"
chmod 600 "$CURL_CFG"
printf 'silent\nshow-error\nlocation\nmax-time = %d\n' "$timeout_s" >>"$CURL_CFG"
write_curl_header "Accept" "application/json"
write_curl_header "User-Agent" "FloofClaw-web_search/1.0"

http_code=""
case "$provider" in
  brave)
    base="${base_override:-https://api.search.brave.com}"
    base="${base%/}"
    write_curl_header "X-Subscription-Token" "$api_key"
    http_code="$(curl -K "$CURL_CFG" -o "$RESP_FILE" -w '%{http_code}' \
      "${base}/res/v1/web/search?q=${encoded_query}&count=${max_results}" 2>"$ERR_FILE" || true)"
    ;;
  tavily)
    base="${base_override:-https://api.tavily.com}"
    base="${base%/}"
    write_curl_header "Authorization" "Bearer $api_key"
    write_curl_header "Content-Type" "application/json"
    body="$(jq -cn --arg q "$query" --argjson n "$max_results" \
      '{query:$q,max_results:$n,include_answer:true}')"
    http_code="$(curl -K "$CURL_CFG" -X POST -d "$body" -o "$RESP_FILE" -w '%{http_code}' \
      "${base}/search" 2>"$ERR_FILE" || true)"
    ;;
  searxng)
    base="${base_override:-$searxng_url}"
    base="${base%/}"
    http_code="$(curl -K "$CURL_CFG" -o "$RESP_FILE" -w '%{http_code}' \
      "${base}/search?q=${encoded_query}&format=json" 2>"$ERR_FILE" || true)"
    ;;
  gemini)
    base="${base_override:-https://generativelanguage.googleapis.com}"
    base="${base%/}"
    write_curl_header "x-goog-api-key" "$api_key"
    write_curl_header "Content-Type" "application/json"
    prompt_text="Search the live web and answer concisely with specific facts for: ${query}"
    body="$(jq -cn --arg p "$prompt_text" \
      '{contents:[{role:"user",parts:[{text:$p}]}],tools:[{google_search:{}}],generationConfig:{temperature:0.1,maxOutputTokens:512}}')"
    http_code="$(curl -K "$CURL_CFG" -X POST -d "$body" -o "$RESP_FILE" -w '%{http_code}' \
      "${base}/v1beta/models/${gemini_model}:generateContent" 2>"$ERR_FILE" || true)"
    ;;
esac

if [ -z "$http_code" ] || [ "$http_code" = "000" ]; then
  err_msg="$(tr '\n' ' ' <"$ERR_FILE" 2>/dev/null || true)"
  emit_error WEB_SEARCH_FAILED "web_search ($provider) request failed: ${err_msg:-network error}"
fi
if ! [[ "$http_code" =~ ^2[0-9][0-9]$ ]]; then
  api_err="$(jq -r '.error.message // .message // .detail // empty' "$RESP_FILE" 2>/dev/null || true)"
  [ -n "$api_err" ] || api_err="$(head -c 300 "$RESP_FILE" 2>/dev/null | tr '\n' ' ' || true)"
  emit_error WEB_SEARCH_FAILED "web_search ($provider) returned HTTP ${http_code}: ${api_err}"
fi

# Normalize provider JSON into {answer, results:[{title,url,snippet}]}.
norm_json=""
case "$provider" in
  brave)
    norm_json="$(jq -c --argjson n "$max_results" '
      {
        answer: "",
        results: ([.web.results[]? | {
          title: ((.title // "") | tostring | .[0:140]),
          url: ((.url // "") | tostring | .[0:240]),
          snippet: ((.description // "") | tostring | gsub("[\\r\\n\\t]+"; " ") | .[0:220])
        } | select(.url != "" or .title != "")] | .[:$n])
      }' "$RESP_FILE" 2>/dev/null)" ||
      emit_error WEB_SEARCH_FAILED "web_search (brave) returned non-JSON or unexpected payload."
    ;;
  tavily)
    norm_json="$(jq -c --argjson n "$max_results" '
      {
        answer: ((.answer // "") | tostring | gsub("[\\r\\n]+"; " ") | .[0:700]),
        results: ([.results[]? | {
          title: ((.title // "") | tostring | .[0:140]),
          url: ((.url // "") | tostring | .[0:240]),
          snippet: ((.content // "") | tostring | gsub("[\\r\\n\\t]+"; " ") | .[0:220])
        } | select(.url != "" or .title != "")] | .[:$n])
      }' "$RESP_FILE" 2>/dev/null)" ||
      emit_error WEB_SEARCH_FAILED "web_search (tavily) returned non-JSON or unexpected payload."
    ;;
  searxng)
    norm_json="$(jq -c --argjson n "$max_results" '
      {
        answer: "",
        results: ([.results[]? | {
          title: ((.title // "") | tostring | .[0:140]),
          url: ((.url // "") | tostring | .[0:240]),
          snippet: ((.content // "") | tostring | gsub("[\\r\\n\\t]+"; " ") | .[0:220])
        } | select(.url != "" or .title != "")] | .[:$n])
      }' "$RESP_FILE" 2>/dev/null)" ||
      emit_error WEB_SEARCH_FAILED "web_search (searxng) returned non-JSON or unexpected payload."
    ;;
  gemini)
    norm_json="$(jq -c --argjson n "$max_results" '
      def clean_text: tostring | gsub("[\\r\\n]+"; "\n") | gsub("^[[:space:]]+|[[:space:]]+$"; "");
      {
        answer: (([.candidates[0].content.parts[]? | select(.thought != true) | .text // empty] | join("\n")) | clean_text | .[0:1200]),
        results: ([.candidates[0].groundingMetadata.groundingChunks[]?.web?
          | select((.uri // "") != "" or (.title // "") != "")
          | {
              title: ((.title // "") | tostring | .[0:140]),
              url: ((.uri // "") | tostring | .[0:240]),
              snippet: ""
            }] | unique_by(.url + "|" + .title) | .[:$n])
      }' "$RESP_FILE" 2>/dev/null)" ||
      emit_error WEB_SEARCH_FAILED "web_search (gemini) returned non-JSON or unexpected payload."
    ;;
esac

# Build final bounded JSON strictly under 3600 bytes (< RT_LARGE 4096).
build_envelope() {
  local text_cap="$1" snippet_cap="$2" res_cap="$3" truncated="$4"
  jq -cn \
    --arg handle "$handle" \
    --arg provider "$provider" \
    --arg query "$query" \
    --argjson norm "$norm_json" \
    --argjson tcap "$text_cap" \
    --argjson scap "$snippet_cap" \
    --argjson rcap "$res_cap" \
    --argjson trunc "$truncated" '
    ($norm.results[:$rcap] | map({
      title: .title,
      url: .url,
      snippet: (.snippet[0:$scap])
    })) as $res |
    (
      (if ($norm.answer // "") != "" then $norm.answer + "\n\n" else "" end) +
      (if ($res | length) > 0 then
        "Sources:\n" + ($res | to_entries | map(
          "\(.key + 1). \(if .value.title != "" then .value.title else .value.url end)" +
          (if .value.url != "" then " — \(.value.url)" else "" end) +
          (if .value.snippet != "" then "\n   \(.value.snippet)" else "" end)
        ) | join("\n"))
      elif ($norm.answer // "") == "" then
        "No web search results found for: " + $query
      else "" end)
    ) as $full_text |
    ($full_text | length > $tcap) as $text_cut |
    (if $text_cut then ($full_text[0:$tcap] + "...") else $full_text end) as $bounded_text |
    {
      events: [],
      result: ({
        status: "finished",
        handle: $handle,
        provider: $provider,
        query: $query,
        result_count: ($res | length),
        results: $res,
        text: $bounded_text,
        truncated: ($trunc or $text_cut)
      }),
      error: null
    }'
}

CEILING_TOTAL=3600
text_cap=1600
snippet_cap=180
res_cap="$max_results"
truncated=false
out="$(build_envelope "$text_cap" "$snippet_cap" "$res_cap" "$truncated")"

while [ "${#out}" -gt "$CEILING_TOTAL" ]; do
  truncated=true
  if [ "$snippet_cap" -gt 60 ]; then
    snippet_cap=$((snippet_cap - 40))
  elif [ "$text_cap" -gt 400 ]; then
    text_cap=$((text_cap - 200))
  elif [ "$res_cap" -gt 1 ]; then
    res_cap=$((res_cap - 1))
  else
    text_cap=200
    snippet_cap=0
    res_cap=0
    out="$(build_envelope "$text_cap" "$snippet_cap" "$res_cap" true)"
    break
  fi
  out="$(build_envelope "$text_cap" "$snippet_cap" "$res_cap" "$truncated")"
done

printf '%s\n' "$out"
