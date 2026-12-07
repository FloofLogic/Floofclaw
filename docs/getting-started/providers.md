# Provider setup
<!-- ai-doc: category=getting-started | tasks="Configure LLM providers (Gemini, OpenAI, Anthropic, OpenRouter, local servers), model profiles, auth keys, and limits" | tags="providers, llm-registry, model-profiles, gemini, openai, anthropic, openrouter" -->

**Preconditions:** build with libcurl support (`make -j4`) and choose the floop
you want to run. Keep keys in the auth store with `auth set-stdin`, or in the
documented environment variable; never put a key in JSON or a command argument.

## How resolution works
<!-- ai: id=provider-resolution | tasks="Trace model.ref -> model_profiles.json -> llm_registry.json -> auth store resolution" | tags="profile-resolution, llm-registry-lookup" -->

Every LLM call follows one visible chain:

```text
floops/<name>/agents/<agent>/agent.json  model.ref
    -> config/model_profiles.json        profile id, provider id, model id
    -> config/llm_registry.json          transport kind, URL, auth route
    -> auth store or named environment variable
```

Startup resolves that chain before accepting work. A missing profile,
provider, or key stops the command and prints its fix. The provider `kind`
selects the wire format, headers, media support, usage parser, and SSE stream
decoder through one `LlmKind` table.

All four HTTP provider families (`gemini_key`, `http` Anthropic Messages,
`openai_chat`/`openai_compat`, and `openai_responses`) stream Server-Sent
Events when an interactive or WebSocket progress pipe is attached. Set
`FCLAW_DISABLE_LLM_STREAM=1` to force non-streaming responses for debugging.
Raw wire responses (SSE or JSON) are still preserved under
`provider_calls/NNN_raw_response.json`, and transport retries stop once any
user-visible text delta has been emitted.

## Native tool calling and structured prompts
<!-- ai: id=provider-native-tools | tasks="Configure profile tool_calling mode (auto, native, prompt), prompt caching, and native tool normalization across providers" | tags="native-tools, tool-calling, prompt-caching" -->

HTTP providers send structured v2 requests (`NNN_<step>.llm_request.json`
written beside the flat `NNN_<step>.input.json`) with separate `system`
instructions, multi-turn `messages[]`, and provider-native tool definitions:

- **Anthropic (`http`):** sends `system` and the final tool definition with
  `cache_control: {"type": "ephemeral"}`, maps `args_schema` to `input_schema`,
  and reads `tool_use` content blocks (both non-streaming and SSE).
- **OpenAI Chat / Compat (`openai_chat`, `openai_compat`):** sends a leading
  `system` message and `tools: [{"type":"function","function":...}]`, reading
  `tool_calls` (both non-streaming and SSE).
- **OpenAI Responses (`openai_responses`):** sends `instructions`, flat
  `tools: [{"type":"function",...}]`, and `input[]`, reading `function_call`
  output items and SSE deltas.
- **Gemini (`gemini_key`):** sends `systemInstruction`, maps `"assistant"` to
  `"model"` in `contents[]`, recursively strips `additionalProperties` and
  `$schema` inside `functionDeclarations`, omits `responseMimeType` when tools
  are active, and reads `functionCall` parts.

Dotted internal calls (`task.update`) map to wire-safe `task_update` and back
on extraction. Extracted native tool calls normalize into the same canonical
`{"calls":[...]}` intent envelope; when a model replies with plain assistant
text and the agent permits messaging, the runtime streams those deltas live and
normalizes the reply into a `message` call. Multi-turn output repair appends
`[assistant, user]` turns to `messages[]` while keeping `system` and `tools`
byte-identical for prefix caching.

A profile in `config/model_profiles.json` may set optional `"tool_calling"`:

- `"auto"` (default) — sends native tools on HTTP providers when the agent
  exposes tools, and falls back cleanly otherwise.
- `"native"` — forces structured native tool calling on HTTP providers.
- `"prompt"` — disables native tool schemas and sends the flat rendered prompt
  text (useful for local or legacy models without function-calling support).

To try any recipe with the one-agent starter, change the `hello` profile in
`config/model_profiles.json`, then run:

```bash
./bin/fclaw run -h --text "Say hello in one sentence"
```

For a new profile instead, add it to `config/model_profiles.json` and change
`model.ref` in `floops/hello/agents/hello/agent.json` to its id. That is the
two-file switch for `hello`; for a multi-agent floop, update each LLM agent
that should share the new profile.

## Gemini
<!-- ai: id=provider-gemini | tasks="Configure Gemini API key, thinkingConfig effort settings, and Gemini model profiles" | tags="gemini-key, gemini-setup" -->

To use Gemini, store the key without putting it in shell history:

```bash
./bin/fclaw auth set-stdin -h gemini_key
```

Alternatively set `GEMINI_API_KEY` in the environment that starts FloofClaw.
The committed `chat`, `responses`, and `floofclaw_manager` profiles already
use the `gemini_key` provider. A minimal profile is:

```json
{
  "id": "my_gemini",
  "provider": "gemini_key",
  "model": "gemini-2.5-flash-lite",
  "max_output_tokens": 4096
}
```

The provider's optional local limits live in `config/llm_registry.json`:

```json
"limits": { "rpm": 15, "daily": 500, "daily_tokens": 2000000 }
```

Omit a limit for no local cap; `0` deliberately blocks calls. These are local
guardrails, not a claim about the account's server-side quota. `daily_tokens`
caps a provider's input plus output tokens per local day. FloofClaw records
token facts and never prices them: convert a dollar budget to tokens at your
own rate, and use Tokenwatch (`app/tokenwatch/`) for cost estimates. The
retired `daily_usd` key is refused at load, naming `daily_tokens`, so a
configured cap can never silently become no cap.

Before dispatch, the runtime reserves a ceiling for the request: one token
per byte of text plus a 1,024-token serializer allowance, 8,192 tokens for
each attached media item, and the profile's full `max_output_tokens`. The
reservation is written under a lock before any network request, so a crash
mid-call leaves it charged to the day. Once the call's outcome is known, the
ledger is corrected:

- A response that reports usage replaces the ceiling with the reported
  `input_tokens + output_tokens`, so ordinary work spends the cap at the
  provider's count rather than the ceiling's.
- A failure before any request byte left the process (DNS, connection
  refused, TLS setup, a request the runtime could not build) returns the
  reservation in full. The call-count limits still charge the attempt.
- A definite refusal — HTTP 400, 401, 403, 404, 413, or 422 on the final
  attempt, with no earlier attempt ending ambiguously — also returns the
  reservation: the provider rejected the request without running it.
- Anything else — a timeout, a reset mid-transfer, HTTP 408, 429, or 5xx —
  keeps the ceiling, because the provider may have consumed the request.

Each `provider_calls/NNN_meta.json` records `budget_outcome` (`settled`,
`released`, `kept`, or `none`), `budget_reserved_tokens`, and
`budget_settled_tokens`. A floop `retry_attempts` re-issue is its own call
with its own reservation and settlement. A blocked call sends no network
request; its raw provider artifact is `provider_budget_exceeded` with reason
`daily_tokens`, the cap, the tokens already reserved, and the request's
ceiling.

The 8,192-token media allowance exceeds the largest single image on the
supported providers. A multi-page document, audio, or video can use more;
settlement still records the true count, so one such turn can overshoot the
cap by the difference.

The day and minute windows follow the local clock and only roll forward: a
clock stepped backwards keeps counting against the window it already opened.
The usage ledger stores every provider's `input_tokens` as the whole prompt
(cached parts included, with `provider_cached_input_tokens` and
`provider_cache_creation_input_tokens` as reported subsets) and
`output_tokens` as every billed output token, provider-reported thinking
included.

A model profile may also declare `"effort": "low"`, `"medium"`, or
`"high"`. Gemini 2.5 profiles map those values to tested numeric thinking
budgets (512, 1024, and 4096 tokens); newer Gemini models receive
`generationConfig.thinkingConfig.thinkingLevel`. A Gemini 2.5 Flash or
Flash-Lite profile without `effort` sends `thinkingBudget: 0` — thinking off,
the fast default every deployment had before 0.30.0; other Gemini models
without `effort` omit `thinkingConfig` and keep the provider default. See
[Executors and model profiles](../concepts/executors.md#model-effort).

## OpenAI
<!-- ai: id=provider-openai | tasks="Configure OpenAI chat completions and responses endpoints with API key auth" | tags="openai-key, openai-responses" -->

The official OpenAI chat-completions route uses the `openai_chat` transport
and a Bearer token:

```bash
./bin/fclaw auth set-stdin -h openai_key
```

The committed `openai_chat` profile is ready to select (replace the model ID
with one available to your account if needed):

```json
{
  "id": "openai_chat",
  "provider": "openai_key",
  "model": "gpt-5.4"
}
```

The chat transport sends `max_output_tokens` as OpenAI's
`max_completion_tokens`, sends profile `effort` as `reasoning_effort`, and
omits `temperature` so reasoning and non-reasoning chat models share one safe
shape. The registry also ships `openai_responses_key` for the OpenAI Responses
wire format; that transport sends `max_output_tokens` unchanged and sends
`effort` as `"reasoning": {"effort": ...}`. Profiles without `effort` omit
either effort field. Generic OpenAI-compatible servers remain on the separate
`openai_compat` kind, which keeps their widely supported `max_tokens` field
and `temperature: 0`; use that kind for vLLM, LM Studio, Ollama, LiteLLM, and
OpenRouter. Choose a model that accepts the selected effort control; the
provider remains the authority on supported values. See
[Executors and model profiles](../concepts/executors.md#model-effort).

## Anthropic
<!-- ai: id=provider-anthropic | tasks="Configure Anthropic Messages API provider and effort output_config" | tags="anthropic-key, claude-api" -->

Anthropic uses the native Messages request shape, `x-api-key`, and the
required `anthropic-version` header:

```bash
./bin/fclaw auth set-stdin -h anthropic_key
```

The committed `anthropic_chat` profile is ready to select:

```json
{
  "id": "anthropic_chat",
  "provider": "anthropic",
  "model": "claude-sonnet-4-6",
  "max_output_tokens": 4096
}
```

Both `anthropic` and its compatibility alias `anthropic_key` use provider
kind `http`; in this runtime that kind specifically means the Anthropic
Messages shape.

Anthropic profiles send `effort` inside the native Messages
`output_config` object. Accepted values are `low`, `medium`, `high`, `xhigh`,
and `max`; unsupported values fail before dispatch. Omit it for the model
default. This control does not require an Anthropic beta header.

## OpenRouter
<!-- ai: id=provider-openrouter | tasks="Configure OpenRouter chat/responses endpoints and provider rate/budget limits" | tags="openrouter-key, openrouter-setup" -->

One OpenRouter key can access many models, including models OpenRouter marks
free. Store it or use the registry's `OPENROUTER_API_KEY` fallback:

```bash
./bin/fclaw auth set-stdin -h openrouter_key
```

The committed registry ships `openrouter_chat` and `openrouter_responses`
providers. Add a profile pointing at either provider:

```json
{
  "id": "openrouter_example",
  "provider": "openrouter_chat",
  "model": "deepseek/deepseek-v4-flash:free"
}
```

Model availability and free-tier limits belong to OpenRouter and can change;
replace the model id with one currently available to your account.

## Local OpenAI-compatible servers
<!-- ai: id=provider-local | tasks="Connect LM Studio, Ollama, vLLM, or LiteLLM local loopback OpenAI-compatible endpoints" | tags="local-llm, ollama, vllm, lmstudio, litellm" -->

Ollama, vLLM, LM Studio, and similar servers use the same profile shape. The
committed registry supplies these loopback examples:

| Server | Provider id | Default URL |
|---|---|---|
| Ollama | `local_ollama` | `http://127.0.0.1:11434/v1/chat/completions` |
| vLLM or generic server | `local_vllm` | `http://127.0.0.1:1234/v1/chat/completions` |
| LM Studio | `local_lmstudio` | `http://127.0.0.1:1234/v1/chat/completions` |

Start the server and load a model first, then add a profile using the exact
model id exposed by that server:

```json
{
  "id": "my_local_model",
  "provider": "local_ollama",
  "model": "qwen3:8b"
}
```

Loopback providers omit `auth_endpoint`, so no key is read or transmitted.
To use another port, duplicate a provider entry and change only its id and
loopback URL.

### LiteLLM on port 4000

The committed registry includes this provider for a LiteLLM proxy with no
virtual-key requirement:

```json
{
  "id": "local_litellm",
  "kind": "openai_compat",
  "url": "http://127.0.0.1:4000/v1/chat/completions"
}
```

Then use it directly from a profile:

```json
{
  "id": "litellm_chat",
  "provider": "local_litellm",
  "model": "YOUR_LITELLM_MODEL_ALIAS"
}
```

For a virtual key, select the committed `litellm_bearer` provider, which adds:

```json
"auth_endpoint": "openai_key",
"auth_env": "LITELLM_API_KEY"
```

The auth endpoint selects the existing Bearer-header route. The named
environment variable keeps the LiteLLM credential separate from an OpenAI
auth-store entry. Set only the environment variable in the gateway
environment; do not write its value into the registry.

## What is not implemented
<!-- ai: id=provider-unsupported | tasks="Check unsupported provider transports such as OAuth browser flows" | tags="unsupported-providers, oauth-not-implemented" -->

The registry provider `openai_oauth` (kind `openai_codex_oauth`) and provider
`anthropic_oauth` (also kind `anthropic_oauth`) are marked `unsupported`
because those transport kinds are not implemented. They are not aliases for
API-key providers, and startup rejects a profile that resolves to either one.
Use `openai_key`, `anthropic`, or the managed Codex/Claude worker actions
instead.

## Verify and inspect
<!-- ai: id=provider-verify | tasks="Verify provider calls via live-smoke, provider_calls artifacts, and fclaw usage" | tags="provider-verify, live-smoke" -->

After a successful call, inspect the selected provider and wire artifacts:

```bash
RUN_ID=run_001  # replace with the generated run_id printed by fclaw
./bin/fclaw view -a "$RUN_ID"
ls "workspace/runs/$RUN_ID/provider_calls/"
```

Raw request and response bodies are retained there. Authentication headers
and key values are not written to those artifacts or to the event log.
