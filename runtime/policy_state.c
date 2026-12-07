/* Policy gate deferred-decision store — bounded durable storage for actions
 * deferred by an external policy gate, awaiting an out-of-band decision via
 * `fclaw policy decide`.
 *
 * The kernel is a walker, not a judge: it never implements allowlists, human
 * approval prompts, or external service clients. When a configured policy gate
 * returns {"decision":"defer"}, the kernel freezes the exact validated action
 * and arguments here alongside a one-shot CSPRNG capability token handed to
 * the gate via FCLAW_POLICY_TOKEN. Any external system holding that token
 * (human CLI, webhook service, cron verifier, another floop) resolves the
 * record through one generic callback (`fclaw policy decide`).
 *
 * Security & resource invariants:
 *   - Bounded at POLICY_MAX_ITEMS (32). On-demand transient allocation only:
 *     0 B static BSS, 0 B idle RAM, 0 heap allocations on non-deferred runs.
 *   - Persisted atomically with mode 0600 (`workspace/memory/state/policy_pending.json`).
 *   - Secret token is compared in constant time, never included in snapshots,
 *     event logs, prompts, or CLI list output, and cleared on terminal flip. */

#include "runtime.h"

#include "bus/bus.h"
#include "support/fsutil.h"
#include "support/heap_guard.h"
#include "support/json.h"
#include "support/timing.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define POLICY_STATE_PATH  "workspace/memory/state/policy_pending.json"
#define POLICY_CLAIM_CHAN  "policy"

typedef struct {
  char decision_id[RT_SMALL];
  char token[RT_OPERATION_TOKEN_HEX + 1]; /* secret; cleared on terminal */
  char status[RT_SMALL];                  /* "pending" | "allowed" | "denied" */
  char action[RT_SMALL];
  char args_json[RT_POLICY_ARGS_MAX];
  char source_agent[RT_SMALL];
  char request_id[RT_SMALL];
  char run_id[RT_SMALL];
  char context_id[RT_MED];
  char channel[RT_SMALL];
  char adapter_id[RT_SMALL];
  char origin_event_id[RT_SMALL];
  char ref_json[RT_MED];
  char task_id[RT_SMALL];
  long long work_rev;
  char trigger_event_id[RT_SMALL];
  char reason[RT_MED];
  long long created_ms;
  long long resolved_ms;
} PolicyItem;

typedef struct {
  PolicyItem items[POLICY_MAX_ITEMS];
  size_t count;
} PolicyStore;

static int ct_eq(const char *a, const char *b) {
  size_t la, lb, i;
  unsigned char diff = 0;
  if (!a || !b) return 0;
  la = strlen(a);
  lb = strlen(b);
  if (la == 0 || la != lb) return 0;
  for (i = 0; i < la; ++i)
    diff |= (unsigned char)(a[i] ^ b[i]);
  return diff == 0;
}

static int load_store(PolicyStore *st) {
  char *text = NULL;
  JsonRef root, arr;
  st->count = 0;
  if (fs_read_text(POLICY_STATE_PATH, &text, FS_READ_TEXT_DEFAULT_CAP) != 0 || !text)
    return 0;
  if (json_ref_top_object(text, &root) != 0 ||
      json_ref_object_get_array(&root, "pending", &arr) != 0) {
    fc_xfree(text);
    return 0;
  }
  for (size_t i = 0; i < json_ref_array_size(&arr) && st->count < POLICY_MAX_ITEMS; ++i) {
    JsonRef item, args_ref, ref_ref;
    PolicyItem *p = &st->items[st->count];
    if (json_ref_array_get(&arr, i, &item) != 0 || item.type != JSON_REF_OBJECT)
      continue;
    memset(p, 0, sizeof(*p));
    if (json_ref_object_get_string(&item, "decision_id", p->decision_id,
                                   sizeof(p->decision_id)) != 0 ||
        !p->decision_id[0])
      continue;
    (void)json_ref_object_get_string(&item, "token", p->token, sizeof(p->token));
    if (json_ref_object_get_string(&item, "status", p->status, sizeof(p->status)) != 0 ||
        !p->status[0])
      snprintf(p->status, sizeof(p->status), "pending");
    (void)json_ref_object_get_string(&item, "action", p->action, sizeof(p->action));
    if (json_ref_object_get(&item, "args", &args_ref) == 0 &&
        args_ref.type == JSON_REF_OBJECT) {
      char raw[RT_POLICY_ARGS_MAX];
      if (json_ref_value_copy(&args_ref, raw, sizeof(raw)) != 0 ||
          json_compact(raw, p->args_json, sizeof(p->args_json)) != 0)
        snprintf(p->args_json, sizeof(p->args_json), "{}");
    } else {
      snprintf(p->args_json, sizeof(p->args_json), "{}");
    }
    (void)json_ref_object_get_string(&item, "source_agent", p->source_agent,
                                     sizeof(p->source_agent));
    (void)json_ref_object_get_string(&item, "request_id", p->request_id,
                                     sizeof(p->request_id));
    (void)json_ref_object_get_string(&item, "run_id", p->run_id, sizeof(p->run_id));
    (void)json_ref_object_get_string(&item, "context_id", p->context_id,
                                     sizeof(p->context_id));
    (void)json_ref_object_get_string(&item, "channel", p->channel, sizeof(p->channel));
    (void)json_ref_object_get_string(&item, "adapter_id", p->adapter_id,
                                     sizeof(p->adapter_id));
    (void)json_ref_object_get_string(&item, "origin_event_id", p->origin_event_id,
                                     sizeof(p->origin_event_id));
    if (json_ref_object_get(&item, "ref", &ref_ref) == 0) {
      char raw[RT_MED];
      if (json_ref_value_copy(&ref_ref, raw, sizeof(raw)) == 0 &&
          strcmp(raw, "null") != 0)
        snprintf(p->ref_json, sizeof(p->ref_json), "%s", raw);
    }
    (void)json_ref_object_get_string(&item, "task_id", p->task_id, sizeof(p->task_id));
    (void)json_ref_object_get_long(&item, "work_rev", &p->work_rev);
    (void)json_ref_object_get_string(&item, "trigger_event_id", p->trigger_event_id,
                                     sizeof(p->trigger_event_id));
    (void)json_ref_object_get_string(&item, "reason", p->reason, sizeof(p->reason));
    (void)json_ref_object_get_long(&item, "created_ms", &p->created_ms);
    (void)json_ref_object_get_long(&item, "resolved_ms", &p->resolved_ms);
    st->count++;
  }
  fc_xfree(text);
  return 0;
}

static int find_index(const PolicyStore *st, const char *decision_id) {
  if (!st || !decision_id || !*decision_id) return -1;
  for (size_t i = 0; i < st->count; ++i)
    if (strcmp(st->items[i].decision_id, decision_id) == 0) return (int)i;
  return -1;
}

static int evict_oldest_resolved(PolicyStore *st) {
  for (size_t i = 0; i < st->count; ++i) {
    if (strcmp(st->items[i].status, "pending") == 0) continue;
    memmove(&st->items[i], &st->items[i + 1],
            (st->count - i - 1U) * sizeof(PolicyItem));
    st->count--;
    return 0;
  }
  return -1;
}

static int write_store(const PolicyStore *st) {
  /* Worst case: 32 entries * ~10 KiB each (~320 KiB). */
  size_t cap = 384U * 1024U;
  char *out = (char *)fc_xmalloc(cap);
  size_t pos = 0;
  int rc = -1;
  if (!out) return -1;
  if (fs_mkdir_p("workspace/memory/state") != 0) goto done;
  pos += (size_t)snprintf(out, cap, "{\"pending\":[");
  for (size_t i = 0; i < st->count; ++i) {
    const PolicyItem *p = &st->items[i];
    char eid[RT_MED], etok[RT_OPERATION_TOKEN_HEX * 2 + 4], est[RT_MED];
    char eact[RT_MED], esrc[RT_MED], erid[RT_MED], erun[RT_MED];
    char ectx[RT_LARGE], ech[RT_MED], ead[RT_MED], eorig[RT_MED];
    char etask[RT_MED], etrig[RT_MED], ereason[RT_LARGE];
    const char *args = p->args_json[0] ? p->args_json : "{}";
    const char *ref = p->ref_json[0] ? p->ref_json : "null";
    int n;
    if (json_escape(p->decision_id, eid, sizeof(eid)) != 0 ||
        json_escape(p->token, etok, sizeof(etok)) != 0 ||
        json_escape(p->status, est, sizeof(est)) != 0 ||
        json_escape(p->action, eact, sizeof(eact)) != 0 ||
        json_escape(p->source_agent, esrc, sizeof(esrc)) != 0 ||
        json_escape(p->request_id, erid, sizeof(erid)) != 0 ||
        json_escape(p->run_id, erun, sizeof(erun)) != 0 ||
        json_escape(p->context_id, ectx, sizeof(ectx)) != 0 ||
        json_escape(p->channel, ech, sizeof(ech)) != 0 ||
        json_escape(p->adapter_id, ead, sizeof(ead)) != 0 ||
        json_escape(p->origin_event_id, eorig, sizeof(eorig)) != 0 ||
        json_escape(p->task_id, etask, sizeof(etask)) != 0 ||
        json_escape(p->trigger_event_id, etrig, sizeof(etrig)) != 0 ||
        json_escape(p->reason, ereason, sizeof(ereason)) != 0)
      goto done;
    n = snprintf(
        out + pos, cap - pos,
        "%s{\"decision_id\":\"%s\",\"token\":\"%s\",\"status\":\"%s\","
        "\"action\":\"%s\",\"args\":%s,\"source_agent\":\"%s\","
        "\"request_id\":\"%s\",\"run_id\":\"%s\",\"context_id\":\"%s\","
        "\"channel\":\"%s\",\"adapter_id\":\"%s\",\"origin_event_id\":\"%s\","
        "\"ref\":%s,\"task_id\":\"%s\",\"work_rev\":%lld,"
        "\"trigger_event_id\":\"%s\",\"reason\":\"%s\","
        "\"created_ms\":%lld,\"resolved_ms\":%lld}",
        i ? "," : "", eid, etok, est, eact, args, esrc, erid, erun, ectx,
        ech, ead, eorig, ref, etask, p->work_rev, etrig, ereason,
        p->created_ms, p->resolved_ms);
    if (n < 0 || pos + (size_t)n + 8U >= cap) goto done;
    pos += (size_t)n;
  }
  snprintf(out + pos, cap - pos, "]}\n");
  rc = fs_write_text_atomic(POLICY_STATE_PATH, out);
  if (rc == 0) (void)chmod(POLICY_STATE_PATH, 0600);
done:
  fc_xfree(out);
  return rc;
}

int rt_policy_is_event_type(const char *type) {
  return type && strcmp(type, "policy_resolved") == 0;
}

int rt_policy_save_pending(const RtPolicySnapshot *snap, const char *token) {
  PolicyStore *st;
  PolicyItem *p;
  int idx, rc;
  if (!snap || !snap->decision_id[0] || !snap->action[0] || !token || !*token)
    return -1;
  st = (PolicyStore *)fc_xcalloc(1, sizeof(*st));
  if (!st) return -1;
  (void)load_store(st);
  idx = find_index(st, snap->decision_id);
  if (idx >= 0) {
    /* Idempotent: already recorded under this decision_id. */
    fc_xfree(st);
    return 0;
  }
  if (st->count >= POLICY_MAX_ITEMS && evict_oldest_resolved(st) != 0) {
    (void)rt_narrate("policy pending store full (%zu/%d pending); rejecting deferral for %s",
                     st->count, POLICY_MAX_ITEMS, snap->action);
    fc_xfree(st);
    return -1;
  }
  p = &st->items[st->count++];
  memset(p, 0, sizeof(*p));
  snprintf(p->decision_id, sizeof(p->decision_id), "%s", snap->decision_id);
  snprintf(p->token, sizeof(p->token), "%s", token);
  snprintf(p->status, sizeof(p->status), "pending");
  snprintf(p->action, sizeof(p->action), "%s", snap->action);
  snprintf(p->args_json, sizeof(p->args_json), "%s",
           snap->args_json[0] ? snap->args_json : "{}");
  snprintf(p->source_agent, sizeof(p->source_agent), "%s", snap->source_agent);
  snprintf(p->request_id, sizeof(p->request_id), "%s", snap->request_id);
  snprintf(p->run_id, sizeof(p->run_id), "%s", snap->run_id);
  snprintf(p->context_id, sizeof(p->context_id), "%s", snap->context_id);
  snprintf(p->channel, sizeof(p->channel), "%s", snap->channel);
  snprintf(p->adapter_id, sizeof(p->adapter_id), "%s", snap->adapter_id);
  snprintf(p->origin_event_id, sizeof(p->origin_event_id), "%s", snap->origin_event_id);
  snprintf(p->ref_json, sizeof(p->ref_json), "%s", snap->ref_json);
  snprintf(p->task_id, sizeof(p->task_id), "%s", snap->task_id);
  p->work_rev = snap->work_rev;
  snprintf(p->trigger_event_id, sizeof(p->trigger_event_id), "%s", snap->trigger_event_id);
  snprintf(p->reason, sizeof(p->reason), "%s", snap->reason);
  p->created_ms = snap->created_ms ? snap->created_ms : (long long)timing_stable_wall_ms();
  p->resolved_ms = 0;
  rc = write_store(st);
  fc_xfree(st);
  return rc;
}

int rt_policy_apply_event(const char *type, const char *payload_json) {
  PolicyStore *st;
  JsonRef root;
  char decision_id[RT_SMALL] = "", decision[RT_SMALL] = "", reason[RT_MED] = "";
  int idx, rc = 0;
  if (!rt_policy_is_event_type(type) || !payload_json ||
      json_ref_top_object(payload_json, &root) != 0)
    return -1;
  if (json_ref_object_get_string(&root, "decision_id", decision_id,
                                 sizeof(decision_id)) != 0 ||
      !decision_id[0] ||
      json_ref_object_get_string(&root, "decision", decision,
                                 sizeof(decision)) != 0)
    return -1;
  (void)json_ref_object_get_string(&root, "reason", reason, sizeof(reason));
  st = (PolicyStore *)fc_xcalloc(1, sizeof(*st));
  if (!st) return -1;
  (void)load_store(st);
  idx = find_index(st, decision_id);
  if (idx >= 0) {
    PolicyItem *p = &st->items[idx];
    snprintf(p->status, sizeof(p->status), "%s",
             strcmp(decision, "allow") == 0 ? "allowed" : "denied");
    if (reason[0]) snprintf(p->reason, sizeof(p->reason), "%s", reason);
    p->token[0] = '\0'; /* burn one-shot secret on terminal transition */
    p->resolved_ms = (long long)timing_stable_wall_ms();
    rc = write_store(st);
  }
  fc_xfree(st);
  return rc;
}

int rt_policy_status(const char *decision_id, char *status_out, size_t status_len) {
  PolicyStore *st;
  int idx;
  if (status_out && status_len) status_out[0] = '\0';
  if (!decision_id || !*decision_id) return -1;
  st = (PolicyStore *)fc_xcalloc(1, sizeof(*st));
  if (!st) return -1;
  (void)load_store(st);
  idx = find_index(st, decision_id);
  if (idx < 0) {
    fc_xfree(st);
    return 1;
  }
  if (status_out && status_len)
    snprintf(status_out, status_len, "%s", st->items[idx].status);
  fc_xfree(st);
  return 0;
}

int rt_policy_token_matches(const char *decision_id, const char *token) {
  PolicyStore *st;
  int idx, ok = 0;
  if (!decision_id || !*decision_id || !token || !*token) return 0;
  st = (PolicyStore *)fc_xcalloc(1, sizeof(*st));
  if (!st) return 0;
  (void)load_store(st);
  idx = find_index(st, decision_id);
  if (idx >= 0 && strcmp(st->items[idx].status, "pending") == 0 &&
      st->items[idx].token[0])
    ok = ct_eq(st->items[idx].token, token);
  fc_xfree(st);
  return ok;
}

int rt_policy_snapshot(const char *decision_id, RtPolicySnapshot *out) {
  PolicyStore *st;
  int idx;
  if (!decision_id || !*decision_id || !out) return -1;
  memset(out, 0, sizeof(*out));
  st = (PolicyStore *)fc_xcalloc(1, sizeof(*st));
  if (!st) return -1;
  (void)load_store(st);
  idx = find_index(st, decision_id);
  if (idx < 0) {
    fc_xfree(st);
    return -1;
  }
  {
    const PolicyItem *p = &st->items[idx];
    snprintf(out->decision_id, sizeof(out->decision_id), "%s", p->decision_id);
    snprintf(out->status, sizeof(out->status), "%s", p->status);
    snprintf(out->action, sizeof(out->action), "%s", p->action);
    snprintf(out->args_json, sizeof(out->args_json), "%s", p->args_json);
    snprintf(out->source_agent, sizeof(out->source_agent), "%s", p->source_agent);
    snprintf(out->request_id, sizeof(out->request_id), "%s", p->request_id);
    snprintf(out->run_id, sizeof(out->run_id), "%s", p->run_id);
    snprintf(out->context_id, sizeof(out->context_id), "%s", p->context_id);
    snprintf(out->channel, sizeof(out->channel), "%s", p->channel);
    snprintf(out->adapter_id, sizeof(out->adapter_id), "%s", p->adapter_id);
    snprintf(out->origin_event_id, sizeof(out->origin_event_id), "%s", p->origin_event_id);
    snprintf(out->ref_json, sizeof(out->ref_json), "%s", p->ref_json);
    snprintf(out->task_id, sizeof(out->task_id), "%s", p->task_id);
    out->work_rev = p->work_rev;
    snprintf(out->trigger_event_id, sizeof(out->trigger_event_id), "%s", p->trigger_event_id);
    snprintf(out->reason, sizeof(out->reason), "%s", p->reason);
    out->created_ms = p->created_ms;
    out->resolved_ms = p->resolved_ms;
  }
  fc_xfree(st);
  return 0;
}

int rt_policy_publish_decision_claim(const char *decision_id,
                                     const char *token,
                                     const char *decision,
                                     const char *reason) {
  char envelope_id[BUS_ID_MAX];
  char eid[RT_MED], etok[RT_OPERATION_TOKEN_HEX * 2 + 4];
  char edec[RT_MED], ereason[RT_LARGE];
  char payload[RT_LARGE * 2];
  int n;
  if (!decision_id || !*decision_id || !token || !*token || !decision ||
      (strcmp(decision, "allow") != 0 && strcmp(decision, "deny") != 0))
    return -1;
  if (json_escape(decision_id, eid, sizeof(eid)) != 0 ||
      json_escape(token, etok, sizeof(etok)) != 0 ||
      json_escape(decision, edec, sizeof(edec)) != 0 ||
      json_escape(reason ? reason : "", ereason, sizeof(ereason)) != 0)
    return -1;
  n = snprintf(payload, sizeof(payload),
               "{\"decision_id\":\"%s\",\"policy_token\":\"%s\","
               "\"decision\":\"%s\",\"reason\":\"%s\"}",
               eid, etok, edec, ereason);
  if (n < 0 || (size_t)n >= sizeof(payload)) return -1;
  if (bus_reserve_envelope_id(envelope_id, sizeof(envelope_id)) != 0)
    return -1;
  return bus_publish_stable(envelope_id, POLICY_CLAIM_CHAN,
                            "policy_decision_claim", payload);
}

int rt_policy_list_json(char *out, size_t out_len, int pending_only) {
  PolicyStore *st;
  size_t pos = 0, emitted = 0;
  int rc = -1;
  if (!out || out_len < 32) return -1;
  st = (PolicyStore *)fc_xcalloc(1, sizeof(*st));
  if (!st) return -1;
  (void)load_store(st);
  pos += (size_t)snprintf(out, out_len, "{\"pending\":[");
  for (size_t i = 0; i < st->count; ++i) {
    const PolicyItem *p = &st->items[i];
    char eid[RT_MED], est[RT_MED], eact[RT_MED], esrc[RT_MED];
    char erun[RT_MED], ectx[RT_LARGE], ereason[RT_LARGE];
    int n;
    if (pending_only && strcmp(p->status, "pending") != 0) continue;
    if (json_escape(p->decision_id, eid, sizeof(eid)) != 0 ||
        json_escape(p->status, est, sizeof(est)) != 0 ||
        json_escape(p->action, eact, sizeof(eact)) != 0 ||
        json_escape(p->source_agent, esrc, sizeof(esrc)) != 0 ||
        json_escape(p->run_id, erun, sizeof(erun)) != 0 ||
        json_escape(p->context_id, ectx, sizeof(ectx)) != 0 ||
        json_escape(p->reason, ereason, sizeof(ereason)) != 0)
      goto done;
    n = snprintf(out + pos, out_len - pos,
                 "%s{\"decision_id\":\"%s\",\"status\":\"%s\","
                 "\"action\":\"%s\",\"source_agent\":\"%s\","
                 "\"run_id\":\"%s\",\"context_id\":\"%s\","
                 "\"reason\":\"%s\",\"created_ms\":%lld,\"resolved_ms\":%lld}",
                 emitted ? "," : "", eid, est, eact, esrc, erun, ectx,
                 ereason, p->created_ms, p->resolved_ms);
    if (n < 0 || pos + (size_t)n + 8U >= out_len) goto done;
    pos += (size_t)n;
    emitted++;
  }
  snprintf(out + pos, out_len - pos, "]}");
  rc = 0;
done:
  fc_xfree(st);
  return rc;
}
