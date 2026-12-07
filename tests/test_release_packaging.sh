#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd -P)"
cd "$root"
bash -n scripts/build_binary_archive.sh

tmp_dir="$(mktemp -d "${TMPDIR:-/tmp}/fclaw-release-packaging.XXXXXX")"
cleanup() {
  rm -rf -- "$tmp_dir"
}
trap cleanup EXIT INT TERM

fixture="$tmp_dir/source"
mkdir -p "$fixture/scripts" "$fixture/runtime" "$tmp_dir/fake-bin" "$tmp_dir/out"
cp scripts/build_binary_archive.sh "$fixture/scripts/build_binary_archive.sh"
cp runtime/version.h "$fixture/runtime/version.h"
cp LICENSE "$fixture/LICENSE"
git -C "$fixture" init -q
git -C "$fixture" add .
git -C "$fixture" \
  -c user.name=release-test -c user.email=release-test@example.invalid \
  commit -qm fixture

cat > "$tmp_dir/fake-bin/docker" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
printf '%s\n' "$*" >> "$FCLAW_FAKE_DOCKER_LOG"
case "${1:-}" in
  version|start|exec|rm) exit 0 ;;
  create) printf 'fake-container\n' ;;
  cp)
    if [[ "${2:-}" == - ]]; then
      cat >/dev/null
    else
      printf 'fake static Linux binary\n' > "$3"
      chmod 0755 "$3"
    fi
    ;;
  *) exit 2 ;;
esac
EOF
chmod 0755 "$tmp_dir/fake-bin/docker"

export FCLAW_FAKE_DOCKER_LOG="$tmp_dir/docker.log"
PATH="$tmp_dir/fake-bin:$PATH" \
  "$fixture/scripts/build_binary_archive.sh" \
    --target linux-x86_64-musl "$tmp_dir/out" > "$tmp_dir/build.out"

version="$(sed -n 's/^#define FCLAW_VERSION "\([^"]*\)"/\1/p' runtime/version.h)"
archive="$tmp_dir/out/floofclaw-v${version}-linux-x86_64-musl.tar.gz"
[[ -f "$archive" ]]
[[ -f "$archive.sha256" ]]
grep -Fq 'binary-archive: PASS target=linux-x86_64-musl' "$tmp_dir/build.out"
grep -Eq 'create --platform linux/amd64 alpine@sha256:[0-9a-f]{64}' \
  "$tmp_dir/docker.log"
grep -Fq 'readelf -lW bin/fclaw' "$tmp_dir/docker.log"
grep -Fq 'readelf -dW bin/fclaw' "$tmp_dir/docker.log"
grep -Fq 'run_in_isolated_copy.sh ./bin/fclaw run -a --text hello' \
  "$tmp_dir/docker.log"
tar -tzf "$archive" | grep -Fq \
  "floofclaw-v${version}-linux-x86_64-musl/bin/fclaw"
gzip -cd "$archive" > "$tmp_dir/archive.tar"
if grep -a -q 'LIBARCHIVE.xattr' "$tmp_dir/archive.tar"; then
  printf 'release archive retained host extended attributes\n' >&2
  exit 1
fi

if "$fixture/scripts/build_binary_archive.sh" \
     --target linux-not-real "$tmp_dir/out" \
     > "$tmp_dir/bad.out" 2> "$tmp_dir/bad.err"; then
  printf 'release packaging accepted an unsupported target\n' >&2
  exit 1
fi
grep -Fq 'unsupported target: linux-not-real' "$tmp_dir/bad.err"
# The public tree never carries GitHub Actions. The private release gate owns
# the separate assertion that its non-shipping manifest declares this path.
[ ! -e .github/workflows ]
printf 'release packaging contract: PASS\n'
