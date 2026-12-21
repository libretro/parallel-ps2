#!/bin/sh
# The core is becoming C89 throughout, a unit at a time. This keeps the
# direction one way: every C++ source still in the core (an .inl counts
# unless a C unit includes it) is listed in cxx-files.txt, a C++ source
# that is not listed fails (write it in C), and a listed one that is gone
# fails too, so the list is cut down in the change that converts it and
# cannot grow back. The C units also keep to C89's comments: MSVC's C
# front end and the other C89 lanes take // only as an extension
# (tests/cheaders checks the headers they include). The negative cases
# check both are caught. Nor may two sources of one directory differ only
# by extension: both would build one object file.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

# Files the C units reach, by the preprocessor, with every renderer on
# as the builds have it. (Its paths are the root's: resolved there, not
# in whatever directory this runs from.) -MG lets a unit whose SDK header is missing here
# still report the rest.
c_reach() {
	(cd "$1" && find pcsx2 common libretro \( -path libretro/libretro-common -o -name 3rdparty \) -prune \
		-o -name '*.c' -print) | LC_ALL=C sort > "$TMP/units"
	INC="-I$1 -I$1/pcsx2 -I$1/pcsx2/x86 -I$1/common -I$1/common/include -I$1/libretro"
	INC="$INC -I$1/libretro/libretro-common/include -I$1/3rdparty -I$1/3rdparty/include -I$1/3rdparty/vulkan-headers/include"
	FEAT="-DENABLE_VULKAN -DHAVE_PARALLEL_GS -DENABLE_OPENGL -DHAVE_OPENGL -DHAVE_HW -DHAVE_D3D11 -DHAVE_D3D12"
	(cd "$1" && tr '\n' '\0' < "$TMP/units" |
		xargs -0 -n 8 -P "${JOBS:-4}" ${CC:-gcc} -std=gnu89 -DNDEBUG -msse4.1 $FEAT $INC -MM -MG 2>/dev/null) |
		tr ' \\' '\n\n' | grep -E '\.(h|inl)$' | grep -v '^/usr' |
		(cd "$1" && xargs -r realpath -m --relative-to=.) | cat - "$TMP/units" | LC_ALL=C sort -u |
		existing "$1" > "$TMP/reach"
}

# The names on stdin that are files under $1. An if, not `[ ] && echo`:
# that body hands the loop a failure whenever the last name is one -MG
# made up, and set -e ends the run there without a word.
existing() {
	while read -r f; do if [ -f "$1/$f" ]; then echo "$f"; fi; done
}

# C++ sources: the C++ extensions, and .inl files no C unit includes.
cxx_sources() {
	(cd "$1" && find pcsx2 common libretro \( -path libretro/libretro-common -o -name 3rdparty \) -prune \
		-o \( -name '*.cpp' -o -name '*.cc' -o -name '*.cxx' -o -name '*.hpp' -o -name '*.inl' \) -print) |
		LC_ALL=C sort | LC_ALL=C comm -23 - "$TMP/reach"
}

# C++ sources a build file names wherever they are, under any option: a
# unit compiled from outside pcsx2/, common/ and libretro/, or only when a
# switch is flipped, is C++ in the core all the same. (The reference
# emitter sat in tests/emitter behind C89_EMITTER=0, unseen by the scan
# above.) The Makefiles' paths start at the root; a CMakeLists.txt's are
# its own directory's.
build_listed() {
	(cd "$1" && {
		for mk in Makefile Makefile.common; do
			[ -f "$mk" ] && grep -ohE '[A-Za-z0-9_./$(){}-]+\.(cpp|cc|cxx)\b' "$mk" |
				sed -e 's|^\$(CORE_DIR)/||' -e 's|^\$(LRPS2_DIR)/|pcsx2/|'
		done
		find . \( -name 3rdparty -o -name .git -o -name tests \) -prune -o -name CMakeLists.txt -print |
		while read -r cm; do
			d=$(dirname "$cm")
			grep -ohE '[A-Za-z0-9_./${}-]+\.(cpp|cc|cxx)\b' "$cm" |
				sed -e 's|^\${CMAKE_CURRENT_SOURCE_DIR}/||' -e 's|^\${CMAKE_SOURCE_DIR}/|/|' |
				while read -r f; do
					case "$f" in /*) echo "${f#/}" ;; *) echo "$d/$f" ;; esac
				done
		done
	} | xargs -r realpath -m --relative-to=. | grep -vE '^(3rdparty|deps)/' | LC_ALL=C sort -u | existing "$1")
}

# compare <found> <listed>: reports and fails on any difference
compare() {
	NEW=$(LC_ALL=C comm -23 "$1" "$2")
	GONE=$(LC_ALL=C comm -13 "$1" "$2")
	[ -z "$NEW" ] && [ -z "$GONE" ] && return 0
	for f in $NEW; do echo "  FAIL: $f is C++: write it in C89"; done
	for f in $GONE; do echo "  FAIL: $f is gone: drop it from tests/cxxshrink/cxx-files.txt"; done
	return 1
}

# line comments outside block comments and literals, one per file
line_comments() {
	for f in "$@"; do
		awk -v F="$f" '
		{
			s = $0; out = ""; i = 1; n = length(s)
			while (i <= n) {
				c = substr(s, i, 1); d = substr(s, i, 2)
				if (inblk) { if (d == "*/") { inblk = 0; i += 2 } else i++; continue }
				if (d == "/*") { inblk = 1; i += 2; continue }
				if (c == "\"" || c == "\047") {
					q = c; i++
					while (i <= n && substr(s, i, 1) != q) { if (substr(s, i, 1) == "\\") i++; i++ }
					i++; continue
				}
				if (d == "//") { printf "  FAIL: %s:%d: // comment in a C unit\n", F, NR; bad = 1; exit }
				i++
			}
		}
		END { exit bad }' "$f" || echo "$f"
	done
}

LIST="$DIR/cxx-files.txt"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

echo "== C++ in the core only shrinks =="
c_reach "$ROOT"
cxx_sources "$ROOT" > "$TMP/scanned"
build_listed "$ROOT" > "$TMP/built"
LC_ALL=C sort -u "$TMP/scanned" "$TMP/built" > "$TMP/found"
compare "$TMP/found" "$LIST"
echo "  $(wc -l < "$LIST") C++ sources left"

echo "== C units use C89 comments =="
HITS=$(cd "$ROOT" && line_comments $(cat "$TMP/units") | grep FAIL || true)
if [ -n "$HITS" ]; then
	echo "$HITS"
	exit 1
fi
echo "  none"

# Sources in one directory that differ only by extension: the Makefile
# builds each into the same object file (dir/name.o), and one quietly
# takes the other's place -- the trap a converted unit falls into when its
# C half is named after the C++ half that stays (shader.c by shader.cpp).
same_object() {
	(cd "$1" && find pcsx2 common libretro \( -path libretro/libretro-common -o -name 3rdparty \) -prune \
		-o \( -name '*.c' -o -name '*.cpp' -o -name '*.cc' -o -name '*.cxx' -o -name '*.S' -o -name '*.s' \) -print) |
		sed 's/\.[A-Za-z]*$//' | LC_ALL=C sort | uniq -d
}

echo "== no two sources build one object =="
CLASH=$(same_object "$ROOT")
if [ -n "$CLASH" ]; then
	echo "$CLASH" | sed 's/^/  FAIL: two sources build /; s/$/.o/'
	exit 1
fi
echo "  none"

echo "== negative: a new C++ unit and a stale entry are caught, a made-up name is not =="
{ cat "$TMP/found"; echo pcsx2/arm64/recR5900_arm64.cpp; } | LC_ALL=C sort > "$TMP/grown"
if compare "$TMP/grown" "$LIST" > "$TMP/out"; then echo "  FAIL: a new .cpp passed"; exit 1; fi
grep -q 'recR5900_arm64.cpp is C++' "$TMP/out" || { cat "$TMP/out"; exit 1; }
{ cat "$LIST"; echo pcsx2/GS/converted_long_ago.cpp; } | LC_ALL=C sort > "$TMP/stale"
if compare "$TMP/found" "$TMP/stale" > "$TMP/out"; then echo "  FAIL: a stale entry passed"; exit 1; fi
grep -q 'is gone' "$TMP/out" || { cat "$TMP/out"; exit 1; }
printf 'pcsx2/Config.h\nzz/made-up-by-MG.h\n' > "$TMP/names"
existing "$ROOT" < "$TMP/names" > "$TMP/kept" || { echo "  FAIL: a missing last name failed the filter"; exit 1; }
[ "$(cat "$TMP/kept")" = pcsx2/Config.h ] || { echo "  FAIL: the filter kept $(cat "$TMP/kept")"; exit 1; }
printf 'int a; /* ok // */\nconst char* s = "http://x";\nint b; // no\n' > "$TMP/t.c"
line_comments "$TMP/t.c" | grep -q 't.c:3' || { echo "  FAIL: a // comment passed"; exit 1; }
mkdir -p "$TMP/tree/pcsx2/x" "$TMP/tree/common" "$TMP/tree/libretro"
: > "$TMP/tree/pcsx2/x/unit.c"
: > "$TMP/tree/pcsx2/x/unit.cpp"
[ "$(same_object "$TMP/tree")" = pcsx2/x/unit ] || { echo "  FAIL: a .c and a .cpp of one name passed"; exit 1; }
echo "  ok"
