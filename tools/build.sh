#!/usr/bin/env bash
# Build the BareMetal on-device tools (edit.app and cc.app).
# Usage: tools/build.sh [output-dir]   (default: ../sys)
set -e

ROOT="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$ROOT/../sys}"
mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"
BUILD="$(mktemp -d "${TMPDIR:-/tmp}/bm-tools.XXXXXX")"
trap 'rm -rf "$BUILD"' EXIT

if [ -n "${BMFS_VOLUME_BLOCKS:-}" ]; then
	VOLUME_BLOCKS="$BMFS_VOLUME_BLOCKS"
else
	BMFS_SIZE="${BMFS_SIZE:-128}"
	case "$BMFS_SIZE" in
	''|*[!0-9]*) echo "Invalid BMFS_SIZE: $BMFS_SIZE" >&2; exit 1 ;;
	esac
	VOLUME_BLOCKS=$((10#$BMFS_SIZE / 2))
fi
case "$VOLUME_BLOCKS" in
''|*[!0-9]*) echo "Invalid BMFS_VOLUME_BLOCKS: $VOLUME_BLOCKS" >&2; exit 1 ;;
esac
if [ "$VOLUME_BLOCKS" -lt 3 ]; then
	echo "BMFS volume must have at least 3 blocks (6 MiB)" >&2
	exit 1
fi

CFLAGS="-c -m64 -nostdlib -nostartfiles -nodefaultlibs -ffreestanding -falign-functions=16 -fomit-frame-pointer -mno-red-zone -fno-builtin -fno-stack-protector -O2 -DBMFS_VOLUME_BLOCKS=${VOLUME_BLOCKS}u"
COMMON="$ROOT/common"

gcc $CFLAGS "$COMMON/crt0.c" -o "$BUILD/crt0.o"
gcc $CFLAGS "$COMMON/runtime.c" -o "$BUILD/runtime.o"
gcc $CFLAGS "$COMMON/baremetal.c" -o "$BUILD/baremetal.o"
gcc $CFLAGS "$COMMON/bmfs.c" -o "$BUILD/bmfs.o"

# Text editor
gcc $CFLAGS "$ROOT/edit/edit.c" -o "$BUILD/edit.o"
ld -T "$COMMON/app.ld" -o "$OUT/edit.app" \
	"$BUILD/crt0.o" "$BUILD/edit.o" "$BUILD/runtime.o" \
	"$BUILD/baremetal.o" "$BUILD/bmfs.o"

# On-device C99-subset compiler
gcc $CFLAGS -I"$ROOT/cc" "$ROOT/cc/cc.c" -o "$BUILD/cc.o"
gcc $CFLAGS -I"$ROOT/cc" "$ROOT/cc/main.c" -o "$BUILD/cc_main.o"
ld -T "$COMMON/app.ld" -o "$OUT/cc.app" \
	"$BUILD/crt0.o" "$BUILD/cc_main.o" "$BUILD/cc.o" "$BUILD/runtime.o" \
	"$BUILD/baremetal.o" "$BUILD/bmfs.o"

cp "$ROOT/examples/hello.c" "$OUT/hello.c"
# Configure tour.c with the same BMFS volume capacity as the tools so its
# extent allocator never writes past a custom-sized (BMFS_SIZE) volume.
sed "s/^unsigned long fs_total_blocks = [0-9][0-9]*;/unsigned long fs_total_blocks = ${VOLUME_BLOCKS};/" \
	"$ROOT/examples/tour.c" > "$OUT/tour.c"
if ! grep -q "^unsigned long fs_total_blocks = ${VOLUME_BLOCKS};$" "$OUT/tour.c"; then
	echo "Failed to configure tour.c for BMFS_VOLUME_BLOCKS=${VOLUME_BLOCKS}" >&2
	exit 1
fi

echo "Built $OUT/edit.app ($(wc -c < "$OUT/edit.app") bytes)"
echo "Built $OUT/cc.app ($(wc -c < "$OUT/cc.app") bytes)"
echo "Copied $OUT/hello.c and $OUT/tour.c"
