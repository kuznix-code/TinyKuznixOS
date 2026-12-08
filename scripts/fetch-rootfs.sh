#!/bin/sh
# fetch-rootfs.sh [arch] - download Alpine minirootfs and unpack it to build/rootfs-<arch> (for `make ROOTFS=...`)
# arch: amd64 | arm64 | riscv64 | i686 | armv7     ALPINE_VERSION defaults to 3.25 (override with ALPINE_VERSION=3.x)
set -e
ARCH=${1:-amd64}; VER=${ALPINE_VERSION:-3.25}
case $ARCH in amd64) A=x86_64;; arm64) A=aarch64;; riscv64) A=riscv64;; i686) A=x86;; armv7) A=armv7;; *) echo "unknown arch $ARCH"; exit 1;; esac
BASE=${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine}/v$VER/releases/$A
DEST=build/rootfs-$ARCH; mkdir -p "$DEST" build/dl
YAML=$(curl -fsSL "$BASE/latest-releases.yaml")
FILE=$(printf '%s\n' "$YAML" | awk '/flavor: alpine-minirootfs/{f=1} f&&/file:/{print $2; exit}')
[ -n "$FILE" ] || { echo "no minirootfs found at $BASE"; exit 1; }
curl -fsSL -o build/dl/$FILE "$BASE/$FILE"
curl -fsSL -o build/dl/$FILE.sha256 "$BASE/$FILE.sha256" && (cd build/dl && sha256sum -c $FILE.sha256)
rm -rf "$DEST" && mkdir -p "$DEST" && tar -xzf build/dl/$FILE -C "$DEST"
echo "Alpine $VER ($A) unpacked to $DEST; build with: make ROOTFS=$DEST"
echo "NOTE: Alpine's busybox needs fork/pipe, which the shim does not implement yet (see docs/ROADMAP)."
