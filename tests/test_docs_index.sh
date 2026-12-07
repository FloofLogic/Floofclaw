#!/usr/bin/env bash
# Contract test for the zero-dependency C11 documentation indexer (tools/docs_index.c).
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$root"

[ -x "$root/bin/fclaw_docs_index" ] || {
  echo "test_docs_index: missing bin/fclaw_docs_index" >&2
  exit 1
}

# 1. Verify the live repository passes --check cleanly.
bash "$root/scripts/docs-index.sh" --check >/dev/null

# 2. Verify synthetic fixture edge cases in an isolated temp repo.
tmp="$(mktemp -d "${TMPDIR:-/tmp}/fclaw-docs-index-test.XXXXXX")"
trap 'rm -rf -- "$tmp"' EXIT

mkdir -p "$tmp/docs"

cat > "$tmp/README.md" <<'EOF'
# Fixture Repo
<!-- ai-doc: category=overview | tasks="Fixture repository overview" | tags="fixture-overview" -->

See [Guide](docs/guide.md#alpha-topic).
EOF

cat > "$tmp/docs/guide.md" <<'EOF'
# Guide
<!-- ai-doc: category=concepts | tasks="Core concepts for fixture" | tags="guide" -->

## Alpha Topic
<!-- ai: id=alpha-topic | tasks="Explain alpha and AI token boundaries" | tags="ai, alpha-topic" -->

This section owns the term AI and discusses alpha rules.

```markdown
## Fake Heading Inside Fence
See [broken](does-not-exist.md).
```

## Plain Main Section
<!-- ai: id=plain-main | tasks="Discuss plain and main text" | tags="plain-main" -->

The main plain detail waits here without the two-letter token.
EOF

# Write and verify indexes in fixture repo.
"$root/bin/fclaw_docs_index" --root "$tmp" --write >/dev/null
"$root/bin/fclaw_docs_index" --root "$tmp" --check >/dev/null

# Verify fenced fake heading was skipped in --toc.
toc_out="$("$root/bin/fclaw_docs_index" --root "$tmp" --toc docs/guide.md)"
if printf '%s\n' "$toc_out" | grep -Fq 'fake-heading'; then
  echo "test_docs_index: fenced heading leaked into --toc" >&2
  exit 1
fi

# Verify whole-token search boundary: "ai" matches alpha-topic, NEVER plain-main.
search_json="$("$root/bin/fclaw_docs_index" --root "$tmp" --search "ai" --json)"
jq -e 'length == 1 and .[0].section == "alpha-topic"' >/dev/null <<<"$search_json" || {
  echo "test_docs_index: whole-token boundary failed for query 'ai': $search_json" >&2
  exit 1
}

# Verify --section extraction returns exact slice.
sec_out="$("$root/bin/fclaw_docs_index" --root "$tmp" --section docs/guide.md#alpha-topic)"
printf '%s\n' "$sec_out" | grep -Fq '# docs/guide.md#alpha-topic' || {
  echo "test_docs_index: --section header mismatch" >&2
  exit 1
}

# Verify index drift fails --check loudly.
printf '\n<!-- drift -->\n' >> "$tmp/docs/DOCS_INDEX.md"
if "$root/bin/fclaw_docs_index" --root "$tmp" --check >/dev/null 2>&1; then
  echo "test_docs_index: --check failed to detect DOCS_INDEX.md drift" >&2
  exit 1
fi
"$root/bin/fclaw_docs_index" --root "$tmp" --write >/dev/null

# Verify broken link fails --check loudly.
printf '\nSee [Missing](docs/missing.md).\n' >> "$tmp/README.md"
if "$root/bin/fclaw_docs_index" --root "$tmp" --check >/dev/null 2>&1; then
  echo "test_docs_index: --check failed to reject broken link" >&2
  exit 1
fi

# Verify broken anchor fails --check loudly.
cat > "$tmp/README.md" <<'EOF'
# Fixture Repo
<!-- ai-doc: category=overview | tasks="Fixture repository overview" | tags="fixture-overview" -->

See [Bad Anchor](docs/guide.md#no-such-heading).
EOF
if "$root/bin/fclaw_docs_index" --root "$tmp" --check >/dev/null 2>&1; then
  echo "test_docs_index: --check failed to reject broken anchor" >&2
  exit 1
fi

# Verify Pandoc {#id} brace syntax is rejected.
cat > "$tmp/README.md" <<'EOF'
# Fixture Repo
<!-- ai-doc: category=overview | tasks="Fixture repository overview" | tags="fixture-overview" -->

## Bad Heading {#pandoc-id}
EOF
if "$root/bin/fclaw_docs_index" --root "$tmp" --check >/dev/null 2>&1; then
  echo "test_docs_index: --check failed to reject Pandoc {#id}" >&2
  exit 1
fi

# Verify cold-start cap overflow on AGENTS.md is rejected.
cat > "$tmp/README.md" <<'EOF'
# Fixture Repo
<!-- ai-doc: category=overview | tasks="Fixture repository overview" | tags="fixture-overview" -->
EOF
{
  printf '# Agents\n'
  printf '<!-- ai-doc: category=operational | tasks="Agent rules" | tags="agents" -->\n'
  for n in $(seq 1 130); do
    printf 'line %s\n' "$n"
  done
} > "$tmp/AGENTS.md"
if "$root/bin/fclaw_docs_index" --root "$tmp" --check >/dev/null 2>&1; then
  echo "test_docs_index: --check failed to reject AGENTS.md cold-start cap overflow" >&2
  exit 1
fi
rm -f "$tmp/AGENTS.md"

# Verify auto-subslicing of oversized ## sections (> 3,000 tokens with >= 2 ###).
{
  printf '# Big Manual\n'
  printf '<!-- ai-doc: category=reference | tasks="Big manual" | tags="big-manual" -->\n\n'
  printf '## Giant Section\n'
  printf '<!-- ai: id=giant | tasks="Giant section" | tags="giant" -->\n\n'
  printf 'Intro paragraph.\n\n'
  printf '### Part One\n\n'
  for n in $(seq 1 400); do
    printf 'alpha beta gamma delta epsilon zeta eta theta iota kappa %s\n' "$n"
  done
  printf '\n### Part Two\n\n'
  for n in $(seq 1 400); do
    printf 'lambda mu nu xi omicron pi rho sigma tau upsilon %s\n' "$n"
  done
} > "$tmp/docs/big.md"
"$root/bin/fclaw_docs_index" --root "$tmp" --write >/dev/null
"$root/bin/fclaw_docs_index" --root "$tmp" --check >/dev/null
big_toc="$("$root/bin/fclaw_docs_index" --root "$tmp" --toc docs/big.md)"
printf '%s\n' "$big_toc" | grep -Fq 'giant/part-one' &&
printf '%s\n' "$big_toc" | grep -Fq 'giant/part-two' || {
  echo "test_docs_index: auto-subslice failed for oversized section: $big_toc" >&2
  exit 1
}

printf 'docs index contract: PASS\n'
