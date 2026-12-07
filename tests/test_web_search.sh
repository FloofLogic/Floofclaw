#!/usr/bin/env bash
# Contract test for actions/common/web_search and bounded output in
# actions/core/bash/run.sh. Runs hermetically against a local loopback server.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$ROOT"

fail() {
  printf 'web-search-test: FAIL: %s\n' "$1" >&2
  exit 1
}

[ -x ./bin/fclaw ] || fail "missing ./bin/fclaw"
[ -x ./actions/common/web_search/run.sh ] || fail "web_search/run.sh not executable"
[ -x ./actions/core/bash/run.sh ] || fail "bash/run.sh not executable"

TMP="$(mktemp -d "${TMPDIR:-/tmp}/fclaw-web-search-test.XXXXXX")"
SERVER_PID=""
cleanup() {
  if [ -n "${SERVER_PID:-}" ]; then
    kill "$SERVER_PID" 2>/dev/null || true
    wait "$SERVER_PID" 2>/dev/null || true
  fi
  rm -rf -- "$TMP"
}
trap cleanup EXIT

# ---- 1. Unconfigured web_search fails loudly with setup instructions ----
REQ='{"request_id":"req_unconf","args":{"op":"start","query":"austin breweries"}}'
if out="$(printf '%s\n' "$REQ" | bash ./actions/common/web_search/run.sh)"; then
  fail "unconfigured web_search unexpectedly succeeded: $out"
fi
jq -e '.error.code == "WEB_SEARCH_NOT_CONFIGURED"' >/dev/null <<<"$out" ||
  fail "expected WEB_SEARCH_NOT_CONFIGURED, got: $out"
grep -Fq 'action:web_search:brave_api_key' <<<"$out" ||
  fail "unconfigured error missing setup hint: $out"

# ---- 2. Loopback HTTP fixture serving Brave, Tavily, SearXNG, Gemini ----
PORT_FILE="$TMP/port.txt"
python3 - "$PORT_FILE" <<'PY' &
import http.server, json, socketserver, sys, urllib.parse

port_file = sys.argv[1]

class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass

    def _send(self, code, obj):
        body = json.dumps(obj).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        parsed = urllib.parse.urlparse(self.path)
        qs = urllib.parse.parse_qs(parsed.query)
        q = (qs.get("q") or [""])[0]
        if parsed.path == "/res/v1/web/search":
            if self.headers.get("X-Subscription-Token") != "secret-brave-123":
                return self._send(401, {"error": {"message": "bad brave key"}})
            if "oversize" in q:
                big = "X" * 3000
                return self._send(200, {"web": {"results": [
                    {"title": f"Result {i}", "url": f"https://example.org/p/{i}", "description": big}
                    for i in range(8)
                ]}})
            return self._send(200, {"web": {"results": [
                {"title": "CMW Brewery", "url": "https://cmwbrewery.com/",
                 "description": "Beer hall and brewery on E Cesar Chavez St in Austin."}
            ]}})
        if parsed.path == "/search":
            return self._send(200, {"results": [
                {"title": "SearXNG Hit", "url": "https://searx.example/hit",
                 "content": "Self-hosted result for " + q}
            ]})
        return self._send(404, {"error": {"message": "not found"}})

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        raw = self.rfile.read(length).decode("utf-8") if length else "{}"
        body = json.loads(raw)
        if self.path == "/search":
            if self.headers.get("Authorization") != "Bearer secret-tavily-456":
                return self._send(401, {"detail": "bad tavily key"})
            return self._send(200, {
                "answer": "Tavily summary for " + body.get("query", ""),
                "results": [
                    {"title": "Tavily Source", "url": "https://tavily.example/src",
                     "content": "Concise tavily snippet."}
                ]
            })
        if self.path.startswith("/v1beta/models/") and self.path.endswith(":generateContent"):
            if self.headers.get("x-goog-api-key") != "secret-gemini-789":
                return self._send(403, {"error": {"message": "bad gemini key"}})
            tools = body.get("tools") or []
            if not any("google_search" in t for t in tools):
                return self._send(400, {"error": {"message": "missing google_search tool"}})
            return self._send(200, {
                "candidates": [{
                    "content": {"parts": [
                        {"thought": True, "text": "internal thought should not leak"},
                        {"text": "Central Machine Works is a beer hall in Austin at 4824 E Cesar Chavez St."}
                    ]},
                    "groundingMetadata": {
                        "groundingChunks": [
                            {"web": {"title": "cmwbrewery.com", "uri": "https://cmwbrewery.com/"}},
                            {"web": {"title": "austin.eater.com", "uri": "https://austin.eater.com/cmw"}}
                        ]
                    }
                }]
            })
        return self._send(404, {"error": {"message": "not found"}})

class Server(socketserver.TCPServer):
    allow_reuse_address = True

with Server(("127.0.0.1", 0), Handler) as httpd:
    port = httpd.server_address[1]
    with open(port_file, "w") as f:
        f.write(str(port))
    httpd.serve_forever()
PY
SERVER_PID=$!

for _ in $(seq 1 50); do
  [ -s "$PORT_FILE" ] && break
  sleep 0.05
done
[ -s "$PORT_FILE" ] || fail "loopback HTTP server failed to bind"
PORT="$(cat "$PORT_FILE")"
BASE="http://127.0.0.1:${PORT}"

# ---- 3. End-to-end via real fclaw secret broker + subprocess action ----
export FCLAW_SECRET_BACKEND=file
export FCLAW_SECRET_PASSPHRASE="test-web-search-passphrase"
mkdir -p workspace config

cat > config/floofclaw_config.json <<EOF
{
  "bot_name": "WebSearchTest",
  "default_floop": "assistant",
  "force_disable": [],
  "actions": {
    "web_search": {
      "provider": "gemini",
      "base_url": "${BASE}",
      "gemini_model": "gemini-2.5-flash"
    }
  },
  "channels": {
    "ws": { "enabled": false },
    "irc": { "enabled": false },
    "discord": { "enabled": false },
    "telegram": { "enabled": false }
  }
}
EOF

printf 'secret-gemini-789' | ./bin/fclaw auth set-stdin -a action:web_search:gemini_api_key >/dev/null
printf 'secret-brave-123' | ./bin/fclaw auth set-stdin -a action:web_search:brave_api_key >/dev/null
printf 'secret-tavily-456' | ./bin/fclaw auth set-stdin -a action:web_search:tavily_api_key >/dev/null

# Verify action catalog discovers web_search with private_credentials.
./bin/fclaw action list -a > "$TMP/actions.json"
jq -e '.[] | select(.name=="web_search" and (.force_disabled // false)==false)' "$TMP/actions.json" >/dev/null ||
  fail "web_search missing or disabled in fclaw action list"

# Drive web_search through a minimal floop so the real kernel secret broker
# services FCLAW_SECRET_FD for Gemini, Brave, Tavily, and SearXNG.
mkdir -p floops/ws_probe/agents/caller
cat > floops/ws_probe/loop.json <<'EOF'
{
  "version": 1,
  "name": "ws_probe",
  "description": "web_search contract fixture",
  "one_pass": true,
  "steps": [
    { "id": "caller", "type": "agent", "agent": "caller" },
    { "id": "dispatch", "type": "builtin", "builtin": "action_runner" }
  ]
}
EOF
cat > floops/ws_probe/agents/caller/agent.json <<'EOF'
{
  "id": "caller",
  "executor": "script",
  "actions": ["web_search", "message"],
  "autocomplete_message_task_on_send": true,
  "listen": ["event"]
}
EOF
cat > floops/ws_probe/agents/caller/run.sh <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
in="$(cat)"
kind="$(jq -r '.event.kind // ""' <<<"$in")"
if [ "$kind" = "operation_result" ]; then
  txt="$(jq -r '.event.payload.result.text // .event.payload.text // .event.text // ""' <<<"$in")"
  jq -cn --arg m "$txt" '{calls:[{name:"message",args:{message:$m}}]}'
else
  q="$(jq -r '.event.text // "test"' <<<"$in")"
  jq -cn --arg q "$q" '{calls:[{name:"web_search",args:{op:"start",query:$q,max_results:5}}]}'
fi
EOF
chmod +x floops/ws_probe/agents/caller/run.sh

run_and_check_backend() {
  local prov="$1" query="$2" expect_str="$3" forbid_str="$4"
  cat > config/floofclaw_config.json <<EOF
{
  "bot_name": "WebSearchTest",
  "default_floop": "ws_probe",
  "force_disable": [],
  "actions": {
    "web_search": {
      "provider": "${prov}",
      "base_url": "${BASE}",
      "searxng_url": "${BASE}",
      "gemini_model": "gemini-2.5-flash"
    }
  },
  "channels": {
    "ws": { "enabled": false },
    "irc": { "enabled": false },
    "discord": { "enabled": false },
    "telegram": { "enabled": false }
  }
}
EOF
  local out run_id reply prev_num prev_run
  out="$(./bin/fclaw run -a --floop ws_probe --text "$query")"
  run_id="$(jq -r '.run_id // empty' <<<"$out")"
  reply="$(jq -r '.result // empty' <<<"$out")"
  [ -n "$run_id" ] || fail "provider=$prov run failed: $out"
  prev_num=$(( 10#${run_id#run_} - 1 ))
  prev_run="$(printf 'run_%03d' "$prev_num")"
  jq -se --arg p "$prov" 'any(.[]; .type=="action_succeeded" and .payload.action=="web_search" and .payload.result.provider==$p)' "workspace/runs/${prev_run}/event_log.jsonl" >/dev/null ||
    fail "provider=$prov did not succeed in workspace/runs/${prev_run}/event_log.jsonl (out=$out)"
  grep -Fq "$expect_str" <<<"$reply" ||
    fail "provider=$prov reply missing expected string '$expect_str' (reply=$reply)"
  if [ -n "$forbid_str" ] && grep -Rq "$forbid_str" "workspace/runs/${prev_run}" "workspace/runs/${run_id}"; then
    fail "provider=$prov leaked forbidden string '$forbid_str'"
  fi
}

run_and_check_backend "gemini"  "Central Machine Works" "4824 E Cesar Chavez" "internal thought"
run_and_check_backend "brave"   "Central Machine Works" "cmwbrewery.com"      "secret-brave-123"
run_and_check_backend "brave"   "oversize payload test" "Result 0"            "secret-brave-123"
run_and_check_backend "tavily"  "Central Machine Works" "Tavily summary"      "secret-tavily-456"
run_and_check_backend "searxng" "Central Machine Works" "SearXNG Hit"         ""

# ---- 4. Verify actions/core/bash/run.sh bounds large stdout and stderr ----
export FCLAW_WORKSPACE_ROOT="$ROOT/workspace"
export FCLAW_SANDBOX_MODE="off"

short_out="$(printf '{"args":{"op":"start","cmd":"printf hello"}}\n' | bash ./actions/core/bash/run.sh)"
jq -e '.result.stdout == "hello" and .result.text == "hello" and (.result.truncated // false) == false' >/dev/null <<<"$short_out" ||
  fail "short bash output regressed: $short_out"

big_out="$(printf '{"args":{"op":"start","cmd":"python3 -c '\''print(\\\"A\\\"*20000)'\''"}}\n' | bash ./actions/core/bash/run.sh)"
[ "${#big_out}" -le 4096 ] || fail "large bash stdout exceeded 4096 bytes (${#big_out})"
jq -e '.result.truncated == true and .result.stdout_bytes >= 20000 and (.result.text | endswith("...[truncated]"))' >/dev/null <<<"$big_out" ||
  fail "large bash stdout missing truncation metadata: $big_out"

set +e
big_err="$(printf '{"args":{"op":"start","cmd":"python3 -c '\''import sys; sys.stderr.write(\\\"E\\\"*20000); sys.exit(2)'\''"}}\n' | bash ./actions/core/bash/run.sh)"
big_rc=$?
set -e
[ "$big_rc" -eq 2 ] || fail "large failing bash lost exit code (got $big_rc)"
[ "${#big_err}" -le 4096 ] || fail "large bash stderr exceeded 4096 bytes (${#big_err})"
jq -e '.result.truncated == true and .result.exit_code == 2 and (.error.message | length) > 0' >/dev/null <<<"$big_err" ||
  fail "large bash stderr envelope invalid: $big_err"

printf 'web-search-test: PASS\n'
