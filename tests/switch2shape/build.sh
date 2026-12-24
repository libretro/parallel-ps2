#!/bin/sh
# The core in its Switch 2 (libounce) configuration, cross-built for
# AArch64 against stand-ins for the SDK (sdk/), linked with every symbol
# resolved. libounce has no <sys/mman.h>, so nommap/ turns that include into
# an error. Catches a Switch 2 gate that no longer compiles or links
# without the SDK at hand; runs nothing. Built twice: as it is by default,
# with the deko3d renderer, against the header in tests/dkgl and no library,
# which is the frontend's; and without the renderer. Needs aarch64-linux-gnu-gcc/g++
# (the tests lane installs them) and skips without them, and builds once,
# in the lane without a sanitizer: SANFLAGS has nothing to check here.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
XCC=${SWITCH2SHAPE_CC:-aarch64-linux-gnu-gcc}
XCXX=${SWITCH2SHAPE_CXX:-aarch64-linux-gnu-g++}
if [ -n "${SANFLAGS:-}${SANITIZER:-}" ]; then
	echo "switch2shape: skipped under a sanitizer"
	exit 0
fi
if ! command -v "$XCC" >/dev/null 2>&1 || ! command -v "$XCXX" >/dev/null 2>&1 \
	|| ! command -v cmake >/dev/null 2>&1; then
	echo "switch2shape: skipped (needs $XCC, $XCXX and cmake)"
	exit 0
fi
GEN="Unix Makefiles"
command -v ninja >/dev/null 2>&1 && GEN=Ninja
OUT=${SWITCH2SHAPE_DIR:-${TMPDIR:-/tmp}/switch2shape}
mkdir -p "$OUT"
"$XCC" -O1 -c "$DIR/sdk/stubs.c" -o "$OUT/stubs.o"
rm -f "$OUT/libounce_stubs.a"
aarch64-linux-gnu-ar rcs "$OUT/libounce_stubs.a" "$OUT/stubs.o" 2>/dev/null \
	|| ar rcs "$OUT/libounce_stubs.a" "$OUT/stubs.o"
cat > "$OUT/toolchain.cmake" <<EOT
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER $XCC)
set(CMAKE_CXX_COMPILER $XCXX)
EOT
# A fresh tree each run: a cache from another checkout or generator
# would be reused. -O0 and no LTO: this checks that it builds and links,
# not how fast. $1 names the tree, $2 are more options.
build() {
	rm -rf "$OUT/$1"
	cmake -S "$ROOT" -B "$OUT/$1" -G "$GEN" \
		-DCMAKE_TOOLCHAIN_FILE="$OUT/toolchain.cmake" \
		-DCMAKE_PROJECT_INCLUDE="$DIR/ounce.cmake" \
		-DCMAKE_BUILD_TYPE=None -DCMAKE_C_FLAGS="-O0 -I$DIR/sdk -I$DIR/nommap" -DCMAKE_CXX_FLAGS="-O0 -I$DIR/sdk -I$DIR/nommap" \
		-DCMAKE_INTERPROCEDURAL_OPTIMIZATION=OFF -DLTO_PCSX2_CORE=OFF \
		-DNINTENDO_SWITCH2=ON $2 \
		-DCMAKE_SHARED_LINKER_FLAGS="-Wl,--no-undefined" \
		-DCMAKE_C_STANDARD_LIBRARIES="$OUT/libounce_stubs.a" \
		-DCMAKE_CXX_STANDARD_LIBRARIES="$OUT/libounce_stubs.a" >"$OUT/$1.configure.log" 2>&1 \
		|| { tail -30 "$OUT/$1.configure.log"; exit 1; }
	cmake --build "$OUT/$1" --target pcsx2_libretro \
		-j "${JOBS:-$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)}" >"$OUT/$1.build.log" 2>&1 \
		|| { grep -E "error|undefined reference" "$OUT/$1.build.log" | head -40; exit 1; }
	test -f "$OUT/$1/pcsx2_libretro_libounce.elf"
}
build build "-DDEKO3D_INCLUDE_DIR=$ROOT/tests/dkgl"
aarch64-linux-gnu-nm "$OUT/build/pcsx2_libretro_libounce.elf" > "$OUT/symbols" 2>/dev/null || nm "$OUT/build/pcsx2_libretro_libounce.elf" > "$OUT/symbols"
grep -q " gs_device_new_deko3d$" "$OUT/symbols" || { echo "  FAIL: no deko3d renderer in it"; exit 1; }
grep -q " w dkDeviceCreate$\| w dkQueueCreate$" "$OUT/symbols" || { echo "  FAIL: drako3d is not the frontend's"; exit 1; }
rm -rf "$OUT/build"
echo "switch2shape: the Switch 2 configuration builds and links, with the deko3d renderer"
build nodeko3d ""
rm -rf "$OUT/nodeko3d"
echo "switch2shape: and without it, where the SDK has no drako3d.h"
