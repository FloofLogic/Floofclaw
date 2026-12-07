# Setting up `web_search`

`web_search` searches the live web by query and returns a bounded summary plus
verified source titles, snippets, and URLs. All credentials are isolated in the
action secret store (`endpoint:action:web_search:*`) and passed to `curl` over
a mode-0600 temporary config file, never in command arguments or logs.

## 1. Choose a backend

`web_search` auto-detects the first configured backend in this order (or you
can pin one via `actions.web_search.provider`):

| Backend | How to configure | Notes |
| --- | --- | --- |
| `brave` | `printf '%s' "$BRAVE_KEY" \| ./bin/fclaw auth set-stdin action:web_search:brave_api_key` | Fast structured titles, snippets, and URLs |
| `tavily` | `printf '%s' "$TAVILY_KEY" \| ./bin/fclaw auth set-stdin action:web_search:tavily_api_key` | Structured results plus optional answer summary |
| `searxng` | Set `actions.web_search.searxng_url` in `config/floofclaw_config.json` (e.g. `"http://127.0.0.1:8888"`) | Keyless self-hosted search |
| `gemini` | `./bin/fclaw auth get gemini_key \| jq -r '.value' \| ./bin/fclaw auth set-stdin action:web_search:gemini_api_key` | Google Search grounding using an existing Gemini API key (default model `gemini-2.5-flash`, override via `actions.web_search.gemini_model`) |

## 2. Enable the action

Fresh clones list `web_search` in `force_disable` until a backend is configured.
Enable it once configured:

```bash
./bin/fclaw config enable web_search
```

## 3. Optional deployment config

```json
"actions": {
  "web_search": {
    "provider": "auto",
    "gemini_model": "gemini-2.5-flash"
  }
}
```
