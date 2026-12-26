#!/bin/sh
# Headers that both languages read, on every target the core ships on.
#
# A header reachable from a .c file has to compile as C89 *and* as C++, and
# the two are easy to drift apart: a bare `struct Foo` used as a type name, a
# reference parameter, an alignas, a std:: declaration that crept in. None of
# those fail the C++ build, so nothing notices until a C unit includes the
# header -- by which time the fix is a cascade rather than a line.
#
# The set of headers is derived, not listed: every header a C unit pulls in,
# by the compiler's own dependency output. A hand-kept list missed
# SingleRegisterTypes.h and VUmicro.h, which is how COP2.c came to break
# every aarch64 lane and the MSVC one at once.
#
# Every header is compiled on its own, from C and from C++, with nothing
# included ahead of it: a header that only works when something else was
# included first is not self-sufficient, and that is how R5900.h came to
# depend on its includer for u32.
#
# Then the same for aarch64, under both front ends, when the cross tools
# are installed. The headers carry an arch-conditional half -- NEON in
# SingleRegisterTypes.h -- that an x86 pass never opens, and CI reaches it
# with four different compilers: GNU on Linux and webOS aarch64, clang on
# Android arm64 and Apple clang on macOS arm64. gcc and clang disagree
# often enough to be worth both. The C units are cross-compiled whole as
# well.
#
# Last, MSVC's C front end. It has a rule gcc and clang do not enforce even
# with -pedantic-errors: a static-storage initializer must be a constant
# expression, and in C a const object is not one. So
#
#   static const uint VU0_MEMMASK = VU0_MEMSIZE - 1;
#
# is an error there and nowhere else. No local compiler reproduces it:
# clang's MSVC target would, but it needs a Windows SDK for even assert.h,
# so there is none here. Instead the preprocessed C view of each header is
# searched for that spelling. The C spelling is a macro or an enum.
#
# MSVC also differs in what a C unit includes. In C mode it has no
# <stdatomic.h>, so retro_atomic.h takes its Interlocked backend and pulls
# in <windows.h>; MinGW takes GCC's builtins and never does. A C unit that
# names something the way winnt.h already does -- Cache.c's CacheData, an
# enumerator of PROCESSOR_CACHE_TYPE -- builds everywhere but MSVC. So the
# C units are compiled once more with MinGW and <windows.h> ahead of them,
# as retro_atomic.h includes it.
#
# That pass keeps implicit declarations an error, and with them every
# warning on: -w would silence the error too. C11's static_assert is a
# macro in glibc's <assert.h> and in no MinGW header, so a C unit calling
# it builds on Linux and calls an undefined function on Windows.
#
# MSVC is still the one lane with no real front end behind it. The last
# pass covers the extensions gcc and clang accept in C89 and MSVC C does
# not; anything else it rejects reaches CI unchecked.
#
# Every pass is a list of independent compiles, so each runs as parallel
# jobs, one per CPU (the script calls itself with --one for an item); each
# item's lines are kept apart and printed in the list's order, so the log
# reads as it did serially.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
SELF="$DIR/build.sh"
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/pcsx2/x86 -I$ROOT/common -I$ROOT/common/include"
INC="$INC -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include"
# The libounce headers arm64/Switch2Jit.c includes, as declarations.
INC="$INC -I$ROOT/tests/switch2shape/sdk"
SKIP='parallel-gs|Granite|DX11|DX12|OpenGL|Vulkan|Deko3D|deko3d|Metal|tests/mtlsim|tests/dkgl|uwp|pcap_io'
CFLAGS="-std=gnu89 -DNDEBUG -Wno-comment -Werror=declaration-after-statement -Werror=implicit-function-declaration"
# offsetof on a type that is not standard-layout is only conditionally
# supported: g++ warns where every C++ unit includes it.
CXXFLAGS="-std=c++17 -DNDEBUG -DPCSX2_CORE -Werror=invalid-offsetof"
A64=aarch64-linux-gnu-gcc
A64XX=aarch64-linux-gnu-g++
A64_CLANG="clang --target=aarch64-linux-gnu"
A64_CLANGXX="clang++ --target=aarch64-linux-gnu"
MINGW=x86_64-w64-mingw32-gcc
# (HAVE_NATIVE_DVD as the unix, win and osx builds have it: libretro/dvd_fallback.c
# is built only with it, and its header turns the functions into macros without)
FEAT="-DENABLE_VULKAN -DHAVE_PARALLEL_GS -DENABLE_OPENGL -DHAVE_OPENGL -DHAVE_HW -DHAVE_NATIVE_DVD -I$ROOT/3rdparty/vulkan-headers/include -I$ROOT/libretro"

check() { # $1 label, then the command; a failure marks the item
	label=$1; shift
	if ! out=$("$@" 2>&1); then
		printf ' FAIL(%s)\n%s\n' "$label" "$out"
		: > "$CHEADERS_TMP/fail/$item_idx"
		return 1
	fi
}
mark_fail() { : > "$CHEADERS_TMP/fail/$item_idx"; }
rel() { echo "$1" | sed "s|^$ROOT/||"; }

# One item of one pass: --one PASS INDEX ITEM, output to its own file
if [ "${1:-}" = "--one" ]; then
	set +e
	pass=$2; item_idx=$3; it=$4
	T="$CHEADERS_TMP/w$item_idx"
	mkdir -p "$T"
	exec > "$CHEADERS_TMP/out/$item_idx"
	case $pass in
	deps)
		gcc $CFLAGS -msse4.1 $INC -MM "$it" 2>/dev/null | tr ' \\' '\n\n' | grep -E '\.(h|inl)$' | grep -v '^/usr'
		;;
	hdr_x86)
		printf '%-40s' "$it"
		printf '#include "%s"\nint main(void) { return 0; }\n' "$ROOT/$it" > "$T/t.c"
		cp "$T/t.c" "$T/t.cpp"
		for CC in gcc clang; do
			command -v "$CC" >/dev/null 2>&1 || continue
			case $CC in gcc) CXX=g++ ;; clang) CXX=clang++ ;; esac
			check "$CC C"    $CC  $CFLAGS   -msse4.1 $INC -fsyntax-only "$T/t.c"   || { rm -rf "$T"; exit 0; }
			check "$CXX C++" $CXX $CXXFLAGS -msse4.1 $INC -fsyntax-only "$T/t.cpp" || { rm -rf "$T"; exit 0; }
		done
		printf ' ok\n'
		;;
	msvc_const)
		hits=$(gcc $CFLAGS -msse4.1 $INC -E "$ROOT/$it" 2>/dev/null |
		       grep -nE '^[[:space:]]*static[[:space:]]+const[[:space:]]+[A-Za-z_0-9 ]+[[:space:]]+[A-Za-z_][A-Za-z_0-9]*[[:space:]]*=[[:space:]]*[^{;]*[A-Za-z_][A-Za-z_0-9]*' |
		       grep -vE '=[[:space:]]*\(?[0-9]')
		if [ -n "$hits" ]; then
			echo "  FAIL: $it"
			echo "$hits" | sed 's/^/        /'
			echo "        MSVC C: initializer is not a constant. Use a macro or an enum."
			mark_fail
		fi
		;;
	msvc_cast)
		hits=$( (gcc $CFLAGS -O2 -msse4.1 $INC -E "$it" 2>/dev/null; gcc $CFLAGS -O2 -mavx2 -mbmi2 $INC -E "$it" 2>/dev/null) |
		       awk -v root="$ROOT" '/^# [0-9]+ "/ { file = $3; gsub(/"/, "", file); mine = index(file, root) == 1; next }
		            mine { print file ": " $0 }' |
		       grep -E '[^A-Za-z_0-9]\((gs_vec4i|gs_vec4f|gs_vec4|gs_vec8i|gs_vec8|__m128i|__m128d|__m128|__m256i|__m256d|__m256)\)[[:space:]]*[A-Za-z_(]' |
		       grep -vE '(sizeof|alignof|_Alignof|__alignof__)[[:space:]]*\((gs_vec|__m)' | sort -u)
		if [ -n "$hits" ]; then
			echo "  FAIL: $(rel "$it")"
			echo "$hits" | sed 's/^/        /'
			echo "        MSVC C: no cast to a vector type; the value already is one."
			mark_fail
		fi
		;;
	msvc_offsetof)
		hits=$( (gcc $CFLAGS -msse4.1 $INC -E "$ROOT/$it" 2>/dev/null; gcc $CFLAGS -mavx2 -mbmi2 $INC -E "$ROOT/$it" 2>/dev/null) |
		       tr '\n' ' ' | grep -oE '__builtin_offsetof *\([^()]*\[[^()]*\)' | sort -u)
		if [ -n "$hits" ]; then
			echo "  FAIL: $it"
			echo "$hits" | sed 's/^/        /'
			echo "        MSVC C: a subscript in offsetof is no constant expression."
			mark_fail
		fi
		;;
	hdr_a64)
		printf '%-40s' "$it"
		printf '#include "%s"\nint main(void) { return 0; }\n' "$ROOT/$it" > "$T/t.c"
		cp "$T/t.c" "$T/t.cpp"
		for cc in $A64S; do
			case $cc in
			gcc)   C=$A64;         CXX=$A64XX ;;
			clang) C=$A64_CLANG;   CXX=$A64_CLANGXX ;;
			esac
			check "aarch64 $cc C"   $C   $CFLAGS   $INC -fsyntax-only "$T/t.c"   || { rm -rf "$T"; exit 0; }
			check "aarch64 $cc C++" $CXX $CXXFLAGS $INC -fsyntax-only "$T/t.cpp" || { rm -rf "$T"; exit 0; }
		done
		printf ' ok\n'
		;;
	unit_a64)
		printf '%-40s' "$(rel "$it")"
		for cc in $A64S; do
			case $cc in gcc) C=$A64 ;; clang) C=$A64_CLANG ;; esac
			check "aarch64 $cc" $C $CFLAGS -Wall -Wextra $INC -fsyntax-only "$it" || { rm -rf "$T"; exit 0; }
		done
		printf ' ok\n'
		;;
	unit_x86)
		printf '%-40s' "$(rel "$it")"
		check "gcc" gcc $CFLAGS -Wall -Wextra -msse4.1 $INC -fsyntax-only "$it" && printf ' ok\n'
		;;
	unit_mingw)
		printf '%-40s' "$(rel "$it")"
		check "mingw + windows.h" $MINGW $CFLAGS -msse4.1 $INC -include "$CHEADERS_TMP/win.h" -fsyntax-only "$it" && printf ' ok\n'
		;;
	msvc_ext)
		out=$(clang -std=c89 -D_GNU_SOURCE -Dinline=__inline__ -DNDEBUG -msse4.1 $INC $FEAT \
		      $MSVC_EXT -fsyntax-only "$it" 2>&1) || { echo "  FAIL: $it"; echo "$out" | sed 's/^/        /'; mark_fail; rm -rf "$T"; exit 0; }
		hits=$(echo "$out" | grep -E '(warning|error):' | grep -vE '/3rdparty/|/libretro-common/|^/usr/')
		if [ -n "$hits" ]; then
			echo "  FAIL: $(rel "$it")"
			echo "$hits" | sed 's/^/        /'
			mark_fail
		fi
		;;
	esac
	rm -rf "$T"
	exit 0
fi

TMP=${TMPDIR:-/tmp}/cheaders.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
CHEADERS_TMP=$TMP
export CHEADERS_TMP
JOBS=$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)

# par PASS: the items on stdin through --one in parallel, then their
# output in order; returns nonzero when any item failed
par() {
	rm -rf "$TMP/out" "$TMP/fail"
	mkdir -p "$TMP/out" "$TMP/fail"
	awk 'NF { printf "%06d %s\n", NR, $0 }' | xargs -P "$JOBS" -L1 sh "$SELF" --one "$1" || true
	for o in "$TMP/out"/*; do [ -f "$o" ] && cat "$o"; done
	[ -z "$(ls "$TMP/fail")" ]
}

UNITS=$(find "$ROOT/pcsx2" -name '*.c' | grep -vE "$SKIP" | sort)

# Tables spliced into the middle of one .c each, under macros that unit
# defines first (and WorkEventCount.h's body, included once a variant).
# Not headers; they are checked through their unit below.
FRAGMENTS='pcsx2/SPU2/interpolate_table.h pcsx2/SPU2/reg_write_table.h pcsx2/WorkEventCountBody.h'
# microVU is one unit built from microVU.h, microVU_IR.h and the .inl
# files they pull in; those are pieces of microVU.c, checked through it.
# The arm64 one is the same: its .inl files are pieces of arm64/aVU.c.
UNITY='^pcsx2/(x86/microVU(_IR)?\.h|x86/microVU_[A-Za-z]+\.inl|microVU/[A-Za-z_]+\.inl|arm64/aVU_[A-Za-z]+\.inl)$'

# What the C units include, transitively, minus the system headers.
HEADERS=$(echo "$UNITS" | par deps | xargs -r realpath -m --relative-to="$ROOT" | sort -u)
for frag in $FRAGMENTS; do HEADERS=$(echo "$HEADERS" | grep -vx "$frag"); done
HEADERS=$(echo "$HEADERS" | grep -vE "$UNITY")
echo "$(echo "$HEADERS" | wc -l) headers reachable from $(echo "$UNITS" | wc -l) C units, $JOBS jobs"

fail=0

echo
echo "=== each header on its own, C89 and C++, x86 ==="
echo "$HEADERS" | par hdr_x86 || fail=1

echo
echo "=== MSVC C: no static const initialized from another const ==="
# Preprocessed as C, so C++-only regions are already gone. A static const
# whose initializer names an identifier -- not a bare number or a cast of
# one -- is what MSVC refuses.
if echo "$HEADERS" | par msvc_const; then echo "  ok"; else fail=1; fi

echo
echo "=== MSVC C: no cast to a vector type ==="
# MSVC's __m128i, __m128 and __m256i are unions, and in C a cast names a
# scalar type: (gs_vec4i)expr is C2440 there even when expr already is
# one, where gcc and clang take a vector cast. Searched in each C unit's
# preprocessed view, the lines from this tree's files only (the compiler's
# own intrinsics headers cast as they please, and optimised, as builds
# are, so they are functions, not macros), at the SSE4 and AVX2 tiers.
if echo "$UNITS" | par msvc_cast; then echo "  ok"; else fail=1; fi

echo
echo "=== MSVC C: no subscript in an offsetof ==="
# MSVC's C offsetof is no constant expression once its member names an
# array's element (offsetof(T, a[0].b) is C2057 in a static assert there);
# the base's offsetof plus the element's offset or size is. Searched in
# each header's preprocessed C view, at the SSE4 and the AVX2 tiers, as
# their halves differ (an expansion spans lines, so each view is one).
if echo "$HEADERS" | par msvc_offsetof; then echo "  ok"; else fail=1; fi

echo
if command -v "$A64" >/dev/null 2>&1; then
	# clang only if it can reach the cross sysroot; it borrows gcc's.
	if clang --target=aarch64-linux-gnu -fsyntax-only -xc /dev/null 2>/dev/null; then
		A64S="gcc clang"
	else
		A64S=gcc
		echo "(aarch64 clang unavailable, gcc only)"
	fi
	export A64S

	echo "=== each header on its own, C89 and C++, aarch64: $A64S ==="
	echo "$HEADERS" | par hdr_a64 || fail=1
	echo
	# The x86 recompilers are not built for aarch64 (Makefile.common's
	# IS_ARM64 list); CpuState.c and JitHash.c are.
	A64_UNITS=$(echo "$UNITS" | grep -vE '/pcsx2/x86/' ; echo "$UNITS" | grep -E '/pcsx2/x86/(CpuState|JitHash)\.c$')
	echo "=== every C unit aarch64 builds: $A64S ==="
	echo "$A64_UNITS" | par unit_a64 || fail=1
else
	echo "skipping aarch64 (no $A64)"
fi

echo
echo "=== every C unit, x86, -Wall -Wextra ==="
echo "$UNITS" | par unit_x86 || fail=1

echo
if command -v "$MINGW" >/dev/null 2>&1; then
	echo "=== every C unit, with <windows.h> ahead, as MSVC C includes it ==="
	printf '#define WIN32_LEAN_AND_MEAN\n#include <windows.h>\n' > "$TMP/win.h"
	# The arm64 recompilers are not built for Windows, as the x86 ones
	# are not for aarch64.
	echo "$UNITS" | grep -v '/pcsx2/arm64/' | par unit_mingw || fail=1
	echo
	# The units above build with no renderer enabled, so the front end's
	# Vulkan and paraLLEl-GS halves - the renderer hooks it reaches through
	# GSLibretroHooks.h - were never compiled for Windows here.
	echo "=== libretro/main.c with every renderer enabled, as the builds have it ==="
	item_idx=main
	mkdir -p "$TMP/fail"
	for c in gcc "$MINGW"; do
		printf '%-40s' "libretro/main.c ($c)"
		check "$c, renderers on" $c $CFLAGS $FEAT -msse4.1 $INC -fsyntax-only "$ROOT/libretro/main.c" && printf ' ok\n'
	done
	[ -z "$(ls "$TMP/fail")" ] || fail=1
else
	echo "skipping the <windows.h> pass (no $MINGW)"
fi

echo
# gcc and clang take these in a C89 unit as extensions; MSVC's C front end
# stops on them: an empty initializer, a [[...]] attribute, a binary
# literal, a statement expression, a case range, a variable-length array.
# The front end's units are in the list as well as the core's. A //
# comment builds on MSVC but breaks the C89 rule, so it is reported here
# too. Only the tree's own files count; 3rdparty and libretro-common are
# left out. MSVC C takes `inline`, strict C89 does not, so the pass maps
# it to __inline__.
if command -v clang >/dev/null 2>&1; then
	echo "=== every C unit, front end included: no extension MSVC C rejects ==="
	FE_UNITS=$(find "$ROOT/libretro" -maxdepth 1 -name '*.c' | sort)
	C23=-Wc23-extensions   # -Wc2x-extensions before clang 18
	clang $C23 -Werror=unknown-warning-option -fsyntax-only -xc /dev/null 2>/dev/null || C23=-Wc2x-extensions
	MSVC_EXT="-Wno-everything $C23 -Wvla-extension -Wgnu-binary-literal -Wgnu-statement-expression -Wgnu-case-range -Wcomment"
	export MSVC_EXT
	if printf '%s\n%s\n' "$UNITS" "$FE_UNITS" | par msvc_ext; then echo "  ok"; else fail=1; fi
else
	echo "skipping the MSVC C extension pass (no clang)"
fi

echo
[ "$fail" = 0 ] && echo "PASS: headers read as C89 and as C++, under gcc and clang on x86 and aarch64, and as MSVC C, <windows.h> included" || echo "FAIL"
exit $fail
