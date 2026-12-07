#!/usr/bin/env bash
# Shared subprocess lifecycle helpers for managed external coding workers
# (manage_codex, manage_claude). Keeps CLI process supervision, prompt
# assembly, path containment, and completion-claim submission outside the C
# kernel while preserving every managed-operation security invariant.

mw_emit_error() {
  jq -cn --arg message "$1" '{events:[],result:{},error:{message:$message}}'
  exit 1
}

mw_emit_result() {
  jq -cn --argjson result "$1" '{events:[],result:$result,error:null}'
}

mw_now_ms() {
  if [ -n "${FCLAW_BIN:-}" ] && [ -x "${FCLAW_BIN:-}" ]; then
    "$FCLAW_BIN" internal now-ms 2>/dev/null && return 0
  fi
  printf '%s000\n' "$(date +%s)"
}

mw_sanitize_id() {
  local prefix="$1" raw="$2" clean
  clean="$(printf '%s' "$raw" | LC_ALL=C tr -c 'A-Za-z0-9_-' '_')"
  printf '%s%s' "$prefix" "${clean:0:96}"
}

mw_path_is_within() {
  local root="$1" target="$2"
  [ -n "$root" ] && [ -n "$target" ] || return 1
  if [ "$root" = "/" ]; then
    case "$target" in /*) return 0 ;; *) return 1 ;; esac
  fi
  [ "$target" = "$root" ] && return 0
  case "$target" in
    "$root"/*) return 0 ;;
    *) return 1 ;;
  esac
}

mw_relative_dir_valid() {
  local p="$1"
  [ -n "$p" ] || return 1
  [ "$p" = "." ] && return 0
  case "$p" in
    /*|*/|*//*) return 1 ;;
  esac
  local IFS='/' part
  for part in $p; do
    if [ -z "$part" ] || [ "$part" = "." ] || [ "$part" = ".." ]; then
      return 1
    fi
  done
  return 0
}

mw_resolve_launch_path() {
  # Sets MW_ROOT_ABS and MW_CWD_ABS on success; calls mw_emit_error on failure.
  local root_kind="$1" cwd="$2" tool_id="$3" ws_root="$4"
  if ! mw_relative_dir_valid "$cwd"; then
    mw_emit_error "cwd must be a relative directory without empty, dot, or dot-dot components"
  fi
  local base=""
  if [ "$root_kind" = "workspace" ]; then
    [ -n "$ws_root" ] && [ -d "$ws_root" ] || mw_emit_error "workspace root unavailable"
    base="$(cd -P "$ws_root" && pwd -P)" || mw_emit_error "workspace root unavailable"
  elif [ "$root_kind" = "project" ]; then
    [ -n "${ALLOWED_PROJECT_ROOT:-}" ] || \
      mw_emit_error "root=project requires actions.${tool_id}.allowed_project_root"
    [ -d "$ALLOWED_PROJECT_ROOT" ] || \
      mw_emit_error "selected cwd must be an existing directory"
    base="$(cd -P "$ALLOWED_PROJECT_ROOT" && pwd -P)" || \
      mw_emit_error "selected cwd must be an existing directory"
  else
    mw_emit_error "root must be workspace or project"
  fi
  local joined="$base/$cwd"
  [ -d "$joined" ] || mw_emit_error "selected cwd must be an existing directory"
  local resolved=""
  resolved="$(cd -P "$joined" && pwd -P)" || \
    mw_emit_error "selected cwd must be an existing directory"
  mw_path_is_within "$base" "$resolved" || \
    mw_emit_error "selected cwd escapes the configured root"
  MW_ROOT_ABS="$base"
  MW_CWD_ABS="$resolved"
}

mw_extract_deliverable() {
  # Mirrors codex_named_file_deliverable: inspect only text before
  # "\n\nPrior attempt result:" and return the first matching deliverable path.
  local task_text="$1"
  LC_ALL=C awk '
    BEGIN {
      n_ext = split(".md .txt .json .html .htm .csv .yaml .yml .xml .log .sh .js .ts .toml .ini", exts, " ")
      text = ""
    }
    { text = (NR == 1 ? $0 : text "\n" $0) }
    END {
      cut = index(text, "\n\nPrior attempt result:")
      if (cut > 0) text = substr(text, 1, cut - 1)
      len = length(text)
      for (i = 1; i <= n_ext; i++) {
        e = exts[i]
        elen = length(e)
        pos = index(text, e)
        if (pos > 0) {
          after = (pos + elen <= len) ? substr(text, pos + elen, 1) : ""
          if (after !~ /^[A-Za-z0-9]$/) {
            b = pos
            while (b > 1) {
              c = substr(text, b - 1, 1)
              if (c ~ /^[A-Za-z0-9_.\/-]$/) b--
              else break
            }
            print substr(text, b, pos + elen - b)
            exit 0
          }
        }
      }
    }
  ' <<<"$task_text"
}

mw_read_text_clip_to_file() {
  # Reads src_path, strips trailing [ \t\r\n], clips to max_bytes on a UTF-8
  # boundary with the exact "[truncated by FloofClaw: K of N bytes shown]"
  # marker, and writes the clipped text to dst_path. Returns 0 if src_path was
  # readable, 1 otherwise.
  local src_path="$1" dst_path="$2" max_bytes="${3:-8192}"
  [ -n "$src_path" ] && [ -r "$src_path" ] || return 1
  local trimmed="${dst_path}.trim.$$"
  # Strip trailing ASCII whitespace bytes without loading huge strings into argv.
  LC_ALL=C awk '
    { lines[NR] = $0 }
    END {
      last = NR
      while (last > 0) {
        sub(/[ \t\r]+$/, "", lines[last])
        if (lines[last] != "") break
        last--
      }
      for (i = 1; i <= last; i++) {
        printf "%s%s", lines[i], (i < last ? "\n" : "")
      }
    }
  ' "$src_path" >"$trimmed"
  local total
  total="$(wc -c <"$trimmed" | tr -d '[:space:]')"
  if [ "$total" -le "$max_bytes" ]; then
    mv "$trimmed" "$dst_path"
    return 0
  fi
  local probe_marker marker keep
  probe_marker="$(printf '\n[truncated by FloofClaw: %s of %s bytes shown]' "$total" "$total")"
  local mlen
  mlen="$(printf '%s' "$probe_marker" | LC_ALL=C wc -c | tr -d '[:space:]')"
  keep=$((max_bytes - mlen))
  if [ "$keep" -lt 0 ]; then keep=0; fi
  # Back off any trailing UTF-8 continuation bytes (0x80..0xBF) at byte index keep.
  while [ "$keep" -gt 0 ]; do
    local byte_val
    byte_val="$(dd if="$trimmed" bs=1 skip="$keep" count=1 2>/dev/null | od -An -tu1 | tr -d '[:space:]')"
    [ -n "$byte_val" ] || break
    if [ "$byte_val" -ge 128 ] && [ "$byte_val" -le 191 ]; then
      keep=$((keep - 1))
    else
      break
    fi
  done
  marker="$(printf '\n[truncated by FloofClaw: %s of %s bytes shown]' "$keep" "$total")"
  dd if="$trimmed" bs=1 count="$keep" of="$dst_path" 2>/dev/null
  printf '%s' "$marker" >>"$dst_path"
  rm -f "$trimmed"
  return 0
}

mw_write_prompt_file() {
  local prompt_path="$1" instructions_path="$2" task="$3" working_memory="$4"
  local mem="$working_memory"
  [ -n "$mem" ] || mem="(empty)"
  {
    if [ -n "$instructions_path" ] && [ -r "$instructions_path" ]; then
      cat "$instructions_path"
      printf '\n'
    fi
    printf '# Assigned task\n\n%s\n\n' "$task"
    printf '# Shared task working memory\n\n'
    printf 'working_memory is unstructured working text shared by agents handling this task. Read it before acting and append useful discoveries, corrections, attempted approaches, unresolved issues, or likely next steps. Existing text cannot be replaced or erased. To append, run `fclaw action exec --name working_memory_append --args '\''{"working_memory":"new text"}'\''`; task routing is inherited.\n\n'
    printf '%s\n' "$mem"
  } >"$prompt_path"
}

mw_write_state_atomic() {
  local op_dir="$1" json_payload="$2"
  local tmp="$op_dir/state.json.tmp.$$"
  printf '%s\n' "$json_payload" >"$tmp" && mv "$tmp" "$op_dir/state.json"
}

mw_build_result_json() {
  local state_file="$1" tool_id="$2" include_contract="$3" include_root="$4"
  local final_clip_max="${5:-0}"
  jq -cn --slurpfile s "$state_file" \
    --arg tool "$tool_id" \
    --argjson contract "$include_contract" \
    --argjson with_root "$include_root" \
    --argjson clip_max "$final_clip_max" '
    ($s[0]) as $st |
    (($st.op_dir // "") | if contains("/logs/") then split("/logs/") | "logs/" + .[1] else . end) as $log_dir |
    ($st.final_text // "") as $raw_final |
    (if ($clip_max > 0 and ($raw_final | length) > $clip_max) then ($raw_final[0:$clip_max]) else $raw_final end) as $final |
    {
      op_id: ($st.op_id // ""),
      state: ($st.state // "running"),
      tool: $tool,
      cwd: ($st.cwd // "."),
      last_checked_ms: ($st.last_checked_ms // 0),
      needs_input: ($st.needs_input // false),
      pending_input: null,
      text: $final,
      final_text: $final,
      log_dir: $log_dir
    }
    + (if $with_root then {root: ($st.root // "workspace")} else {} end)
    + (if $contract == 1 then {
        status: (if ($st.state // "running") == "running" then "running" else "finished" end),
        handle: ($st.op_id // "")
      } else {} end)
    + (if (($st.expected_path // "") != "" and ($st.state // "") == "succeeded") then {
        path: (if $with_root and (($st.cwd // ".") != ".") and (($st.cwd // "") != "")
               then ($st.cwd + "/" + $st.expected_path)
               else $st.expected_path end)
      } else {} end)
  '
}

mw_check_deliverable_exists() {
  local launch_path="$1" root_path="$2" expected="$3"
  [ -n "$expected" ] || return 0
  local candidate="$launch_path/$expected"
  [ -f "$candidate" ] || return 1
  local dir_part base_part dir_abs
  dir_part="$(dirname "$candidate")"
  base_part="$(basename "$candidate")"
  dir_abs="$(cd -P "$dir_part" 2>/dev/null && pwd -P)" || return 1
  local check_root="${root_path:-$launch_path}"
  mw_path_is_within "$check_root" "$dir_abs/$base_part"
}

mw_finalize_state_file() {
  # Updates state.json from exit_code + final.txt/stdout.jsonl + deliverable
  # verification. Writes clipped final text to $op_dir/clipped_final.txt.
  local op_dir="$1" tool_label="$2"
  local state_file="$op_dir/state.json"
  [ -r "$state_file" ] || return 1

  local cur_state exit_path final_path stdout_path launch_path root_path expected_path pid
  cur_state="$(jq -r '.state // "running"' "$state_file")"
  exit_path="$(jq -r '.exit_path // ""' "$state_file")"
  final_path="$(jq -r '.final_path // ""' "$state_file")"
  stdout_path="$(jq -r '.stdout_path // ""' "$state_file")"
  launch_path="$(jq -r '.launch_path // ""' "$state_file")"
  root_path="$(jq -r '.root_path // ""' "$state_file")"
  expected_path="$(jq -r '.expected_path // ""' "$state_file")"
  pid="$(jq -r '.pid // 0' "$state_file")"

  local exit_code=-1
  if [ -r "$exit_path" ]; then
    exit_code="$(tr -d '[:space:]' <"$exit_path" 2>/dev/null || echo -1)"
    case "$exit_code" in ''|*[!0-9-]*) exit_code=-1 ;; esac
  fi

  local now_ms
  now_ms="$(mw_now_ms)"
  local clip_file="$op_dir/clipped_final.txt"

  if [ "$cur_state" = "running" ]; then
    if [ "$exit_code" -ge 0 ]; then
      :
    elif [ "$pid" -gt 0 ] && kill -0 "$pid" 2>/dev/null; then
      local updated
      updated="$(jq -c --argjson ts "$now_ms" '.last_checked_ms = $ts' "$state_file")"
      mw_write_state_atomic "$op_dir" "$updated"
      return 0
    else
      exit_code=127
      cur_state="failed"
      printf '%s operation ended without a readable exit status.' "$tool_label" >"$clip_file"
    fi
    if [ "$cur_state" = "running" ]; then
      if ! mw_read_text_clip_to_file "$final_path" "$clip_file" 8192 || [ ! -s "$clip_file" ]; then
        if ! mw_read_text_clip_to_file "$stdout_path" "$clip_file" 8192 || [ ! -s "$clip_file" ]; then
          if [ "$exit_code" -eq 0 ]; then
            printf '%s completed.' "$tool_label" >"$clip_file"
          else
            printf '%s failed.' "$tool_label" >"$clip_file"
          fi
        fi
      fi
      if [ "$exit_code" -eq 0 ]; then
        cur_state="succeeded"
      else
        cur_state="failed"
      fi
    fi
  else
    jq -rj '.final_text // ""' "$state_file" >"$clip_file"
  fi

  if [ -n "$expected_path" ] && [ "$cur_state" = "succeeded" ]; then
    if ! mw_check_deliverable_exists "$launch_path" "$root_path" "$expected_path"; then
      printf '%s exited 0 but the named deliverable %s is not present.' "$tool_label" "$expected_path" >"$clip_file"
      expected_path=""
      cur_state="failed"
    fi
  fi

  local updated
  updated="$(jq -c --arg state "$cur_state" \
    --arg expected "$expected_path" \
    --argjson exit_code "$exit_code" \
    --argjson ts "$now_ms" \
    --rawfile final "$clip_file" \
    '.state = $state | .expected_path = $expected | .exit_code = $exit_code | .last_checked_ms = $ts | .final_text = $final' \
    "$state_file")"
  mw_write_state_atomic "$op_dir" "$updated"
}

mw_submit_completion_claim() {
  local op_dir="$1" op_id="$2" op_token="$3" fclaw_bin="$4"
  [ -n "$op_id" ] && [ -n "$op_token" ] && [ -n "$fclaw_bin" ] || return 0
  local state_file="$op_dir/state.json"
  local status result_file="$op_dir/claim_result.json"
  status="$(jq -r 'if .state == "succeeded" then "succeeded" else "failed" end' "$state_file")"
  jq -cn --arg status "$status" --rawfile text "$op_dir/clipped_final.txt" \
    '{status:$status,text:$text}' >"$result_file" || return 1
  for _ in 1 2 3; do
    if "$fclaw_bin" operation complete -a \
         --operation-id "$op_id" --token "$op_token" \
         --result-file "$result_file" >/dev/null 2>&1; then
      return 0
    fi
    sleep 1
  done
  return 1
}

mw_resolve_binary() {
  local bin="$1" action_root="$2"
  case "$bin" in
    /*) printf '%s' "$bin" ;;
    */*)
      if [ -n "$action_root" ]; then
        printf '%s/%s' "$action_root" "$bin"
      else
        printf '%s/%s' "$(pwd -P)" "$bin"
      fi
      ;;
    *) printf '%s' "$bin" ;;
  esac
}
