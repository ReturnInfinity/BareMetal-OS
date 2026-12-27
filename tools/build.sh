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

CFLAGS="-c -m64 -nostdlib -nostartfiles -nodefaultlibs -ffreestanding -falign-functions=16 -fomit-frame-pointer -mno-red-zone -fno-builtin -fno-stack-protector -O2"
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
cp "$ROOT/examples/tour.c" "$OUT/tour.c"

echo "Built $OUT/edit.app ($(wc -c < "$OUT/edit.app") bytes)"
echo "Built $OUT/cc.app ($(wc -c < "$OUT/cc.app") bytes)"
echo "Copied $OUT/hello.c and $OUT/tour.c"
