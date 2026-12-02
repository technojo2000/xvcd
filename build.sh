#!/bin/sh
# Build the xvcd release binary into ./bin using Docker + zig.
#
#   ./build.sh [build]   build into ./bin (default)
#   ./build.sh clean     remove ./bin
set -eu

ROOT=$(cd "$(dirname "$0")" && pwd)
BIN=$ROOT/bin
ZIG_VERSION=0.16.0
TARGET=linux-aarch64

release_notes() {
	commit=$(git -C "$ROOT" rev-parse HEAD)
	if [ -n "$(git -C "$ROOT" status --porcelain)" ]; then
		state="dirty (uncommitted changes)"
	else
		state="clean"
	fi
	echo "xvcd $VERSION"
	echo
	echo "Built:       $(date -u '+%Y-%m-%d %H:%M:%S UTC')"
	echo "Zig version: $ZIG_VERSION"
	echo "Target:      $TARGET (glibc)"
	echo "Commit:      $commit"
	echo "Status:      $state"
}

cmd_build() {
	VERSION=$(git -C "$ROOT" describe --tags --always --dirty)
	# Gather the notes before building, so they reflect the built sources.
	notes=$(release_notes)

	rm -rf "$BIN"
	docker build -f "$ROOT/docker/Dockerfile" \
		--build-arg ASSET="xvcd-$VERSION-$TARGET" \
		--output "type=local,dest=$BIN" "$ROOT"
	printf '%s\n' "$notes" > "$BIN/RELEASE_NOTES.txt"
	echo "Binaries written to $BIN"
}

case "${1:-build}" in
	build) cmd_build ;;
	clean) rm -rf "$BIN"; echo "Removed $BIN" ;;
	*) echo "usage: $0 [build|clean]" >&2; exit 1 ;;
esac
