#!/usr/bin/env bash
# Build, verify, and package a supported FloofClaw binary archive. This
# script never uploads an artifact or changes a remote.
set -euo pipefail

usage() {
  printf '%s\n' \
    "usage: $0 [--allow-dirty] [--target darwin-arm64|linux-x86_64-musl] OUTPUT_DIRECTORY" >&2
}

allow_dirty=0
target=
while [ "$#" -gt 0 ]; do
  case "$1" in
    --allow-dirty)
      allow_dirty=1
      shift
      ;;
    --target)
      [ "$#" -ge 2 ] || { usage; exit 2; }
      target=$2
      shift 2
      ;;
    --help|-h)
      usage
      exit 0
      ;;
    --)
      shift
      break
      ;;
    -*)
      usage
      exit 2
      ;;
    *)
      break
      ;;
  esac
done
[ "$#" -eq 1 ] || { usage; exit 2; }

root="$(cd "$(dirname "$0")/.." && pwd -P)"
[ -f "$root/runtime/version.h" ] || {
  echo "binary-archive: run from a FloofClaw source tree" >&2
  exit 1
}
if [ "$allow_dirty" -ne 1 ] &&
   git -C "$root" rev-parse --is-inside-work-tree >/dev/null 2>&1 &&
   [ -n "$(git -C "$root" status --porcelain --untracked-files=normal)" ]; then
  echo "binary-archive: worktree is dirty; commit release inputs first" >&2
  exit 1
fi

if [ -z "$target" ]; then
  case "$(uname -s):$(uname -m)" in
    Darwin:arm64) target=darwin-arm64 ;;
    Linux:x86_64) target=linux-x86_64-musl ;;
    *)
      echo "binary-archive: no default target for $(uname -s) $(uname -m); use --target" >&2
      exit 1
      ;;
  esac
fi
case "$target" in
  darwin-arm64|linux-x86_64-musl) ;;
  *)
    echo "binary-archive: unsupported target: $target" >&2
    exit 2
    ;;
esac

version="$(sed -n 's/^#define FCLAW_VERSION "\([^"]*\)"/\1/p' "$root/runtime/version.h")"
[ -n "$version" ] || { echo "binary-archive: runtime version is missing" >&2; exit 1; }
output=$1
mkdir -p "$output"
output="$(cd "$output" && pwd -P)"

temporary="$(mktemp -d "${TMPDIR:-/tmp}/floofclaw-binary.XXXXXX")"
container=
cleanup() {
  status=$?
  trap - EXIT INT TERM
  if [ -n "$container" ]; then
    docker rm -f "$container" >/dev/null 2>&1 || true
  fi
  rm -rf -- "$temporary"
  exit "$status"
}
trap cleanup EXIT INT TERM

t_total_start="$(date +%s)"
stage_mark() {
  local label="$1" t0="$2" t1
  t1="$(date +%s)"
  printf 'binary-archive: timing target=%s stage=%s elapsed=%ds\n' "$target" "$label" "$((t1 - t0))"
}

build_darwin_arm64() {
  [ "$(uname -s):$(uname -m)" = Darwin:arm64 ] || {
    echo "binary-archive: darwin-arm64 must be built on macOS arm64" >&2
    exit 1
  }
  cd "$root"
  openssl_prefix="${OPENSSL_PREFIX:-$(brew --prefix openssl@3 2>/dev/null || true)}"
  [ -f "$openssl_prefix/lib/libssl.a" ] &&
  [ -f "$openssl_prefix/lib/libcrypto.a" ] || {
    echo "binary-archive: static OpenSSL 3 archives are required" >&2
    exit 1
  }
  t0="$(date +%s)"
  make release-small \
    RELEASE_SMALL_MAX_BYTES=8388608 \
    OPENSSL_PREFIX="$openssl_prefix" \
    OPENSSL_LIBS="$openssl_prefix/lib/libssl.a $openssl_prefix/lib/libcrypto.a" \
    CURL_CFLAGS='' CURL_LIBS='-lcurl'
  stage_mark "compile_and_strip" "$t0"
  t0="$(date +%s)"
  if otool -L bin/fclaw | grep -Eq '/(opt/homebrew|usr/local)/'; then
    otool -L bin/fclaw >&2
    echo "binary-archive: macOS binary retains a package-manager rpath" >&2
    exit 1
  fi
  ./tests/run_in_isolated_copy.sh ./bin/fclaw run -a --text hello >/dev/null
  stage_mark "verify_and_smoke" "$t0"
  cp bin/fclaw "$temporary/fclaw"
}

build_linux_x86_64_musl() {
  command -v docker >/dev/null 2>&1 || {
    echo "binary-archive: linux-x86_64-musl requires a Docker-compatible engine" >&2
    exit 1
  }
  if ! docker version >/dev/null 2>&1; then
    # Auto-discover a running Colima Docker socket when default DOCKER_HOST
    # is unset so releases do not fail just because docker context wasn't switched.
    if [ -z "${DOCKER_HOST:-}" ]; then
      for sock in \
        "$HOME/.colima/default/docker.sock" \
        "$HOME"/.colima/*/docker.sock; do
        if [ -S "$sock" ] && DOCKER_HOST="unix://$sock" docker version >/dev/null 2>&1; then
          export DOCKER_HOST="unix://$sock"
          break
        fi
      done
    fi
  fi
  docker version >/dev/null 2>&1 || {
    echo "binary-archive: linux-x86_64-musl cannot reach the Docker-compatible engine (start Docker/Colima first, or set DOCKER_HOST)" >&2
    exit 1
  }
  git -C "$root" rev-parse --is-inside-work-tree >/dev/null 2>&1 || {
    echo "binary-archive: linux-x86_64-musl must be built from a Git worktree" >&2
    exit 1
  }

  # The digest pins both the Alpine release and the amd64 builder image. The
  # resulting executable is checked for an ELF interpreter and DT_NEEDED
  # entries before it leaves the container; either one rejects the archive.
  t0="$(date +%s)"
  linux_build_image='alpine@sha256:4bcff63911fcb4448bd4fdacec207030997caf25e9bea4045fa6c8c44de311d1'
  container="$(docker create --platform linux/amd64 "$linux_build_image" tail -f /dev/null)"
  docker start "$container" >/dev/null
  docker exec "$container" mkdir -p /src

  tracked="$temporary/tracked-files"
  git -C "$root" ls-files -z --recurse-submodules > "$tracked"
  (
    cd "$root"
    COPYFILE_DISABLE=1 tar --no-xattrs --null -T "$tracked" -cf -
  ) | docker cp - "$container:/src"
  stage_mark "container_and_copy" "$t0"

  revision="$(git -C "$root" rev-parse --short=12 HEAD)"
  t0="$(date +%s)"
  docker exec -e FCLAW_BUILD_REVISION="$revision" "$container" sh -ceu '
    t_apk0=$(date +%s)
    apk add --no-cache \
      bash brotli-static build-base c-ares-dev curl-dev curl-static file \
      libidn2-static libpsl-static libunistring-static nghttp2-static \
      openssl-dev openssl-libs-static pkgconf rsync zlib-static zstd-static \
      >/dev/null
    t_apk1=$(date +%s)
    printf "binary-archive: timing target=linux-x86_64-musl stage=apk_install elapsed=%ds\n" "$((t_apk1 - t_apk0))"
    [ "$(uname -m)" = x86_64 ]
    cd /src
    t_cc0=$(date +%s)
    curl_cflags="$(pkg-config --cflags libcurl)"
    curl_libs="$(pkg-config --static --libs libcurl)"
    openssl_cflags="-DFCLAW_HAVE_OPENSSL $(pkg-config --cflags openssl)"
    openssl_libs="$(pkg-config --static --libs openssl)"
    jobs="$(nproc 2>/dev/null || echo 4)"
    mkdir -p bin /tmp/fclaw-objs
    make -s FCLAW_ADAPTERS=all print-runtime-srcs > /tmp/fclaw-srcs.txt
    export FCLAW_BUILD_REVISION
    export FCLAW_OPENSSL_CFLAGS="$openssl_cflags"
    export FCLAW_CURL_CFLAGS="$curl_cflags"
    xargs -P "$jobs" -I{} sh -ceu '\''
      src="$1"
      obj="/tmp/fclaw-objs/$(printf "%s" "$src" | tr "/" "_").o"
      # shellcheck disable=SC2086
      cc -std=c11 -Wall -Wextra -Wpedantic \
        -D_DARWIN_C_SOURCE -D_GNU_SOURCE -D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L \
        -Oz -flto -ffunction-sections -fdata-sections \
        -DFCLAW_BUILD_REVISION="\"${FCLAW_BUILD_REVISION}\"" \
        $FCLAW_OPENSSL_CFLAGS -DFCLAW_HAVE_LIBCURL $FCLAW_CURL_CFLAGS \
        -c "$src" -o "$obj"
    '\'' _ {} < /tmp/fclaw-srcs.txt
    # shellcheck disable=SC2086
    cc -Oz -flto=auto -static -Wl,--gc-sections \
      /tmp/fclaw-objs/*.o $curl_libs $openssl_libs -o bin/fclaw
    strip bin/fclaw
    bytes="$(wc -c < bin/fclaw | tr -d " ")"
    if [ "$bytes" -gt 8388608 ]; then
      printf "release-small: %s bytes exceeds 8388608-byte gate\n" "$bytes" >&2
      exit 1
    fi
    printf "release-small: PASS %s bytes <= 8388608 adapters=all\n" "$bytes"
    t_cc1=$(date +%s)
    printf "binary-archive: timing target=linux-x86_64-musl stage=compile_and_link elapsed=%ds (jobs=%s)\n" "$((t_cc1 - t_cc0))" "$jobs"

    t_v0=$(date +%s)
    binary_description="$(file bin/fclaw)"
    printf "%s\n" "$binary_description" | grep -q "ELF 64-bit LSB executable, x86-64"
    printf "%s\n" "$binary_description" | grep -q "statically linked"
    if readelf -lW bin/fclaw | grep -q INTERP; then
      echo "binary-archive: Linux binary retains an ELF interpreter" >&2
      exit 1
    fi
    if readelf -dW bin/fclaw 2>/dev/null | grep -q NEEDED; then
      echo "binary-archive: Linux binary retains a shared-library dependency" >&2
      exit 1
    fi
    channels="$(./bin/fclaw adapters -a)"
    for adapter in discord irc telegram ws; do
      printf "%s\n" "$channels" | grep -q "\"id\":\"$adapter\""
    done
    ./tests/run_in_isolated_copy.sh ./bin/fclaw run -a --text hello >/dev/null
    t_v1=$(date +%s)
    printf "binary-archive: timing target=linux-x86_64-musl stage=verify_and_smoke elapsed=%ds\n" "$((t_v1 - t_v0))"
  '
  stage_mark "container_build_and_verify" "$t0"
  docker cp "$container:/src/bin/fclaw" "$temporary/fclaw"
}

case "$target" in
  darwin-arm64) build_darwin_arm64 ;;
  linux-x86_64-musl) build_linux_x86_64_musl ;;
esac

name="floofclaw-v${version}-${target}"
stage="$temporary/$name"
mkdir -p "$stage/bin"
cp "$temporary/fclaw" "$stage/bin/fclaw"
cp "$root/LICENSE" "$stage/LICENSE"
if [ "$target" = linux-x86_64-musl ]; then
  runtime_note='The executable is fully static; no host libc, libcurl, or OpenSSL is required.'
else
  runtime_note='The executable uses macOS system libcurl and embeds OpenSSL.'
fi
printf '%s\n' \
  "FloofClaw v$version ($target)" \
  "$runtime_note" \
  "Install bin/fclaw on PATH, then run: fclaw setup -h" \
  "Documentation: https://github.com/FloofLogic/Floofclaw" \
  > "$stage/README.txt"
find "$stage" -exec touch -t 200001010000 {} +

archive="$output/$name.tar.gz"
COPYFILE_DISABLE=1 tar --no-xattrs -cf "$temporary/$name.tar" \
  -C "$temporary" "$name"
gzip -n -9 < "$temporary/$name.tar" > "$archive"
if command -v shasum >/dev/null 2>&1; then
  hash="$(shasum -a 256 "$archive" | awk '{print $1}')"
else
  hash="$(sha256sum "$archive" | awk '{print $1}')"
fi
printf '%s  %s\n' "$hash" "$(basename "$archive")" > "$archive.sha256"
t_total_end="$(date +%s)"
printf 'binary-archive: PASS target=%s archive=%s sha256=%s elapsed=%ds\n' \
  "$target" "$archive" "$hash" "$((t_total_end - t_total_start))"
