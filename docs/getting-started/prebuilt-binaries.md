# Prebuilt binaries
<!-- ai-doc: category=getting-started | tasks="Download, verify SHA-256 checksums, and unpack official macOS arm64 and static Linux x86_64 musl release archives" | tags="prebuilt-binaries, release-archives, sha256-verify" -->

Tagged releases carry two native binary assets:

- `floofclaw-vX.Y.Z-darwin-arm64.tar.gz` (with a sibling `.sha256` file)
- `floofclaw-vX.Y.Z-linux-x86_64-musl.tar.gz` (with a sibling `.sha256`
  file)

The archive contains the stripped all-adapter `release-small` binary,
`LICENSE`, and a short install note. The macOS binary links OpenSSL statically
and uses Apple's system libcurl, so it has no Homebrew rpath. The Linux binary
is a fully static x86_64 musl executable: libc, libcurl, and OpenSSL do not
come from the host. Extract the matching archive, put `bin/fclaw` on `PATH`,
and run `fclaw setup -h`.

Download the archive and its checksum from
[FloofClaw Releases](https://github.com/FloofLogic/Floofclaw/releases).

The Linux archive runs on x86_64 Linux and still reads the host's normal
certificate and resolver configuration. Other Linux architectures build from
source — it takes seconds:

```bash
make -j4
./bin/fclaw setup -h
```

See [Installation and Build](installation-and-build.md) for the two optional
libraries (OpenSSL 3, libcurl).

Both archives are built and verified by `scripts/build_binary_archive.sh`; no
hosted CI is involved. The macOS target builds natively. The Linux target uses
the script's digest-pinned x86_64 Alpine builder, then refuses any executable
with an ELF interpreter or shared-library dependency and runs an isolated
`hello` smoke before packaging:

```bash
./scripts/build_binary_archive.sh dist
./scripts/build_binary_archive.sh --target linux-x86_64-musl dist
```

The Linux command needs a running Docker-compatible engine. It does not need
a musl toolchain installed on the host.
