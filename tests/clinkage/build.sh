#!/bin/sh
# What the C units and the C++ units expect of each other's symbols.
#
# Two link failures have reached a delivered patch this way, and a compile
# check cannot see either of them:
#
#   - a C unit calls a function whose only definition is C++-mangled,
#     because the header declaring it has no extern "C". Both sides compile;
#     every call site fails at link. (SaveState_FreezeMem, then
#     vu0ExecMicro/_vu0FinishMicro/intDoBranch.)
#
#   - a C unit defines something the header gives internal linkage in C++
#     and external linkage in C -- a bare `const u32`, a bare `inline`
#     function -- so the second C unit including that header defines it
#     again and the link fails on the duplicate. (EELOAD_START and its
#     three neighbours, count_leading_zero.)
#
#   - a C++ unit declares a C unit's function itself, without extern "C",
#     so it calls the mangled name and nothing defines it. vu0Sync, when
#     VU0 became C: the arm64 recompiler had its own extern for it, and
#     the arm64 units are not built on an x86 host, so the x86 checks
#     below never saw the call. They are cross-built here when
#     aarch64-linux-gnu-g++ is installed.
#
#   - a C++ unit declares a C unit's VARIABLE itself, or reads it through
#     a header with no extern "C". main.c's video_cb, hw_render,
#     setting_hint_widescreen and gs_vr_*, when the front end became C:
#     the GS backends each had their own extern, and only MSVC's link
#     failed, for the reason the next entry gives.
#
#   - a C unit references a VARIABLE whose declaration has C++ language
#     linkage. This one is invisible here however hard you look at the
#     symbols: the ELF ABI does not decorate data symbols, so `psxRegs`
#     is spelled `psxRegs` either way and the link succeeds. MSVC
#     decorates them -- ?psxRegs@@3UpsxRegisters@@A -- so the C unit's
#     undecorated reference resolves to nothing and only the Windows lane
#     fails. Twenty-one symbols did, at once. So that class is checked
#     against the source instead: every data symbol a C object needs and
#     a C++ object defines gets its declaration redeclared extern "C" in
#     a probe TU, and C++ language linkage shows up as a conflict.
#
# Both are about symbols, so this compares symbols. Every .c in the tree is
# built, then every .cpp that builds here, and then:
#
#   1. no global symbol may be defined by two C objects, and
#   2. every symbol a C object leaves undefined must be defined somewhere
#      unmangled -- if the only match is a mangled one, the declaration the
#      C side saw and the definition the C++ side emitted disagree.
#
# The C++ half is built at -O0: this is about which symbols exist and how
# they are spelled, not about codegen. Expect a couple of minutes.
#
# The GS backends need SDK headers that are not always present. They are
# skipped, which is sound here because no C unit reaches them -- if one ever
# does, its symbols show up as findings rather than silence.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
INC="-DHAVE_NATIVE_DVD -I$ROOT -I$ROOT/pcsx2 -I$ROOT/pcsx2/x86 -I$ROOT/common -I$ROOT/common/include"
INC="$INC -I$ROOT/3rdparty -I$ROOT/3rdparty/include -I$ROOT/libretro/libretro-common/include"
# The libounce headers arm64/Switch2Jit.c includes, as declarations.
INC="$INC -I$ROOT/tests/switch2shape/sdk"
# DEV9/net_none.c is the Switch 2 build's net.c, linked in its place
# (tests/switch2shape links that set).
SKIP='parallel-gs|Granite|DX11|DX12|OpenGL|Vulkan|uwp|pcap_io|net_none|Deko3D|Metal'
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 8)}

TMP=${TMPDIR:-/tmp}/clinkage.$$
mkdir -p "$TMP/c" "$TMP/cxx"
trap 'rm -rf "$TMP"' EXIT

obj() { echo "$1" | sed "s|^$ROOT/||" | tr '/' '_' | sed 's/\.[a-z]*$/.o/'; }

# The front end's units are C too, and own the frontend callbacks and the
# options the core reads.
# (side by side, as the C++ below: one by one this was most of the
# suite's quarter of an hour; a unit that does not compile stops xargs)
( find "$ROOT/pcsx2" -name '*.c' | grep -vE "$SKIP|/pcsx2/arm64/"; find "$ROOT/libretro" -maxdepth 1 -name '*.c' ) | sort |
while read -r f; do printf '%s\0%s\0' "$f" "$TMP/c/$(obj "$f")"; done |
xargs -0 -n2 -P "$JOBS" sh -c 'gcc -O2 -DNDEBUG -std=gnu89 -msse4.1 -fno-strict-aliasing '"$INC"' -c "$1" -o "$2" 2>/dev/null ||
	{ echo "FAIL: $1 does not compile as C"; exit 255; }' _ ||
	exit 1
echo "C objects  : $(ls "$TMP/c" | wc -l)"

# xargs does the throttling: a `&` loop with a jobs-based limit does not
# hold in a non-interactive shell, and launching every unit at once buries
# the machine.
find "$ROOT/pcsx2" "$ROOT/libretro" -name '*.cpp' | grep -vE "$SKIP" | sort |
while read -r f; do printf '%s\0%s\0' "$f" "$TMP/cxx/$(obj "$f")"; done |
xargs -0 -n2 -P "$JOBS" sh -c 'g++ -O0 -DNDEBUG -std=c++17 -DPCSX2_CORE '"$INC"' -c "$1" -o "$2" 2>/dev/null || true' _
echo "C++ objects: $(ls "$TMP/cxx" | wc -l)"

# The arm64 recompiler units only build for aarch64, where they take the
# x86 recompilers' place: their C units are checked as a set with the C
# units aarch64 builds, the C++ ones for their calls into C.
mkdir -p "$TMP/a64" "$TMP/a64c"
if command -v aarch64-linux-gnu-g++ >/dev/null 2>&1; then
	for f in $(find "$ROOT/pcsx2/arm64" -name '*.c' | sort); do
		aarch64-linux-gnu-gcc -O2 -DNDEBUG -std=gnu89 -fno-strict-aliasing $INC \
		    -c "$f" -o "$TMP/a64c/$(obj "$f")" 2>/dev/null ||
			{ echo "FAIL: $f does not cross-compile for aarch64"; exit 1; }
	done
	for f in $(find "$ROOT/pcsx2/arm64" -name '*.cpp' | sort); do
		aarch64-linux-gnu-g++ -O0 -DNDEBUG -std=c++17 -DPCSX2_CORE $INC \
		    -c "$f" -o "$TMP/a64/$(obj "$f")" 2>/dev/null ||
			{ echo "FAIL: $f does not cross-compile for aarch64"; exit 1; }
	done
	echo "arm64 C    : $(ls "$TMP/a64c" | wc -l)"
	echo "arm64 C++  : $(ls "$TMP/a64" | wc -l)"
else
	echo "arm64      : skipped, no aarch64-linux-gnu-g++"
fi

nm "$TMP"/c/*.o   | awk '$2 ~ /^[TDBRG]$/   { print $3 }' | sort    > "$TMP/def_c_all"
sort -u "$TMP/def_c_all" > "$TMP/def_c"
nm "$TMP"/cxx/*.o | awk '$2 ~ /^[TDBRGWVi]$/ { print $3 }' | sort -u > "$TMP/def_cxx"
nm "$TMP"/c/*.o   | awk '$1 == "U"          { print $2 }' | sort -u > "$TMP/undef"

echo
echo "== no global symbol defined by two C units =="
dup=$(uniq -d "$TMP/def_c_all")
if [ -n "$dup" ]; then
	echo "$dup" | sed 's/^/  FAIL: defined more than once: /'
	exit 1
fi
echo "  ok"

# The C set aarch64 links: the arm64 units in place of the x86
# recompilers, which keep only the register state and the JitHash stub.
if [ -n "$(ls "$TMP/a64c" 2>/dev/null)" ]; then
	echo
	echo "== aarch64: no global symbol defined by two C units =="
	nm $(ls "$TMP"/c/*.o | grep -v '/pcsx2_x86_' ) "$TMP"/c/pcsx2_x86_CpuState.o "$TMP"/c/pcsx2_x86_JitHash.o \
		"$TMP"/a64c/*.o | awk '$2 ~ /^[TDBRG]$/ { print $3 }' | sort > "$TMP/def_a64_all"
	dup=$(uniq -d "$TMP/def_a64_all")
	if [ -n "$dup" ]; then
		echo "$dup" | sed 's/^/  FAIL: defined more than once: /'
		exit 1
	fi
	echo "  ok"
	nm "$TMP"/a64c/*.o | awk '$2 ~ /^[TDBRG]$/   { print $3 }' | sort -u >> "$TMP/def_c"
	sort -u -o "$TMP/def_c" "$TMP/def_c"
	nm "$TMP"/a64/*.o  | awk '$2 ~ /^[TDBRGWVi]$/ { print $3 }' | sort -u >> "$TMP/def_cxx"
	sort -u -o "$TMP/def_cxx" "$TMP/def_cxx"
	nm "$TMP"/a64c/*.o | awk '$1 == "U"          { print $2 }' | sort -u >> "$TMP/undef"
	sort -u -o "$TMP/undef" "$TMP/undef"
fi

echo
echo "== every symbol the C units need is spelled the way C spells it =="
bad=0
while read -r sym; do
	case $sym in ''|_GLOBAL_*|__*|*@*) continue ;; esac
	grep -qxF "$sym" "$TMP/def_c"   && continue
	grep -qxF "$sym" "$TMP/def_cxx" && continue
	# Nothing defines it unmangled. A mangled match means this tree does
	# define it, just not with the linkage the C side was promised;
	# anything else is libc or libstdc++ and not ours to resolve.
	# _Z<length><name><argument codes>: the length prefix pins the name
	# exactly, and the codes that follow are letters, so anchoring on a
	# non-identifier character after it would never match.
	if grep -qE "^_Z${#sym}${sym}([^A-Za-z0-9_]|[A-Za-z].*)?$" "$TMP/def_cxx"; then
		echo "  FAIL: $sym is defined only C++-mangled;"
		echo "        its declaration needs extern \"C\""
		bad=1
	fi
done < "$TMP/undef"
[ "$bad" = 0 ] && echo "  ok"

echo
echo "== every C function the C++ units call is declared extern \"C\" =="
# A C++ reference to _Z<len><name>... where <name> is a C unit's function
# and no C++ unit defines that mangled symbol: the declaration the caller
# saw lacks extern "C". Nested (_ZN) names cannot be C functions.
nm "$TMP"/c/*.o $(ls "$TMP"/a64c/*.o 2>/dev/null) | awk '$2 ~ /^[TW]$/ { print $3 }' | sort -u > "$TMP/def_c_text"
nm "$TMP"/cxx/*.o $(ls "$TMP"/a64/*.o 2>/dev/null) | awk '$1 == "U" { print $2 }' |
	grep '^_Z[0-9]' | sort -u > "$TMP/undef_cxx"
nm "$TMP"/cxx/*.o $(ls "$TMP"/a64/*.o 2>/dev/null) | awk 'NF == 3 { print $3 }' | sort -u > "$TMP/def_cxx_any"
awk 'NR == FNR { c[$1] = 1; next }
     { if (match($1, /^_Z[0-9]+/)) { n = substr($1, 3, RLENGTH - 2) + 0;
       name = substr($1, RLENGTH + 1, n); if (name in c) print $1 " " name } }' \
	"$TMP/def_c_text" "$TMP/undef_cxx" > "$TMP/cxx_to_c"
rbad=0
while read -r sym name; do
	[ -n "$sym" ] || continue
	grep -qxF "$sym" "$TMP/def_cxx_any" && continue
	echo "  FAIL: a C++ unit calls $name as $sym; the C definition is"
	echo "        unmangled, so the declaration it saw needs extern \"C\""
	rbad=1
done < "$TMP/cxx_to_c"
[ "$rbad" = 0 ] && echo "  ok" || bad=1

echo
echo "== every variable the C units need is declared extern \"C\" =="
# Data symbols only: $2 is D/B/G/R/V for objects, T/W for text. The text
# half is covered by the mangled-name check above; this is the half ELF
# cannot show us.
nm "$TMP"/c/*.o   | awk '$2 ~ /^[TDBGRW]$/ { print $3 }' | sort -u > "$TMP/def_c_data"
nm "$TMP"/cxx/*.o $(ls "$TMP"/a64/*.o 2>/dev/null) | awk '$2 ~ /^[DBGRVdbgrv]$/ { print $3 }' | sort -u > "$TMP/def_cxx_data"
datab=0
comm -12 "$TMP/undef" "$TMP/def_cxx_data" | grep -v '^_' |
	comm -23 - "$TMP/def_c_data" > "$TMP/crossdata"
while read -r sym; do
	[ -n "$sym" ] || continue
	# The declaration, wherever it is. Leading PCSX2_ALIGN/alignas comes
	# off: an attribute cannot precede a linkage specification.
	loc=$(grep -rn "^[[:space:]]*\(PCSX2_ALIGN([^)]*)[[:space:]]*\|alignas([^)]*)[[:space:]]*\)\?extern[^;]*\b$sym\b" \
	      --include=*.h "$ROOT/pcsx2" "$ROOT/common" "$ROOT/libretro" 2>/dev/null | head -1)
	if [ -z "$loc" ]; then
		echo "  FAIL: $sym is defined in C++ and used from C, and no header declares it"
		datab=1; continue
	fi
	hdr=${loc%%:*}
	decl=$(echo "$loc" | cut -d: -f3- |
	       sed 's/^[[:space:]]*//; s/^\(PCSX2_ALIGN([^)]*)\|alignas([^)]*)\)[[:space:]]*//; s#[[:space:]]*//.*##; s#[[:space:]]*/\*.*##')
	printf '#include "%s"\nextern "C" {\n%s\n}\n' "$hdr" "$decl" > "$TMP/probe.cpp"
	g++ -std=c++17 -DNDEBUG -DPCSX2_CORE $INC -fsyntax-only "$TMP/probe.cpp" 2>/dev/null && continue
	echo "  FAIL: $sym has C++ language linkage in $(echo "$hdr" | sed "s|^$ROOT/||")"
	echo "        MSVC decorates the definition; the C reference will not resolve."
	datab=1
done < "$TMP/crossdata"
[ "$datab" = 0 ] && echo "  ok ($(grep -c . "$TMP/crossdata") crossing the boundary)" || bad=1

echo
echo "== every variable a C unit defines reaches C++ with C linkage =="
# The reverse of the check above, and as invisible on ELF: a C++ unit that
# declares main.c's video_cb itself refers to ?video_cb@@3P6AXPEBXII_K@ZEA
# on MSVC, which nothing defines. Read from the source, because the GS
# backends that do most of this are not built here. A C unit's variable
# is declared once, in a header, inside extern "C" -- so a .cpp with its
# own extern for one fails outright, and each header declaration is
# redeclared extern "C" in a probe as above. pcsx2/arm64 is left out: on
# aarch64 its C++ units define those names themselves.
nm "$TMP"/c/*.o | awk '$2 ~ /^[DBGRSC]$/ { print $3 }' | sort -u > "$TMP/def_c_vars"
rdbad=0
grep -rnE '^[[:space:]]*extern[[:space:]]+[^"(;]*;' --include=*.cpp "$ROOT/pcsx2" "$ROOT/libretro" "$ROOT/common" 2>/dev/null |
	grep -v '/libretro-common/' > "$TMP/cxx_externs" || true
while IFS= read -r line; do
	name=$(echo "$line" | cut -d: -f3- | sed -E 's#/\*.*##; s/[[:space:]]*(\[[^]]*\])*[[:space:]]*;.*$//; s/.*[^A-Za-z0-9_]([A-Za-z_][A-Za-z0-9_]*)$/\1/')
	grep -qxF "$name" "$TMP/def_c_vars" || continue
	echo "  FAIL: $(echo "$line" | cut -d: -f1-2 | sed "s|^$ROOT/||") declares C's $name itself;"
	echo "        include the header that declares it extern \"C\""
	rdbad=1
done < "$TMP/cxx_externs"
# (A declaration C++ never sees -- in the C side of an #ifdef __cplusplus,
# or under #ifndef __cplusplus -- is left out: C++ has its own, of its own
# type, and a probe redeclaring it would fail for that alone.)
grep -rlE '^[[:space:]]*(PCSX2_ALIGN\([^)]*\)[[:space:]]*|alignas\([^)]*\)[[:space:]]*)?extern[[:space:]]+[^"(;]*;' \
	--include=*.h "$ROOT/pcsx2" "$ROOT/common" "$ROOT/libretro" 2>/dev/null |
	grep -vE '/libretro-common/|/3rdparty/|/parallel-gs/|/pcsx2/arm64/' |
	while read -r h; do
		awk -v f="$h" '
		# depth of #if nesting; conly[d] set where the level is C-only
		/^[[:space:]]*#[[:space:]]*if/ {
			d++
			conly[d] = conly[d - 1] || ($0 ~ /^[[:space:]]*#[[:space:]]*ifndef[[:space:]]+__cplusplus/) ||
				($0 ~ /^[[:space:]]*#[[:space:]]*if[[:space:]]+!defined\(?[[:space:]]*__cplusplus/)
			cxx[d] = ($0 ~ /^[[:space:]]*#[[:space:]]*ifdef[[:space:]]+__cplusplus/) ||
				($0 ~ /^[[:space:]]*#[[:space:]]*if[[:space:]]+defined\(?[[:space:]]*__cplusplus/)
			next
		}
		/^[[:space:]]*#[[:space:]]*else/ {
			if (cxx[d]) conly[d] = 1
			else if (conly[d] && !conly[d - 1]) conly[d] = 0
			next
		}
		/^[[:space:]]*#[[:space:]]*endif/ { conly[d] = 0; cxx[d] = 0; if (d > 0) d--; next }
		conly[d] { next }
		/^[[:space:]]*(PCSX2_ALIGN\([^)]*\)[[:space:]]*|alignas\([^)]*\)[[:space:]]*)?extern[[:space:]]+[^"(;]*;/ {
			print f ":" FNR ":" $0
		}' "$h"
	done > "$TMP/h_externs" || true
# One probe per header with all its declarations; one per declaration
# only where that fails, to name the culprit.
: > "$TMP/h_vars"
while IFS= read -r line; do
	hdr=$(echo "$line" | cut -d: -f1)
	decl=$(echo "$line" | cut -d: -f3- |
	       sed -E 's/^[[:space:]]*//; s/^(PCSX2_ALIGN\([^)]*\)|alignas\([^)]*\))[[:space:]]*//; s#[[:space:]]*/\*.*##')
	name=$(echo "$decl" | sed -E 's/[[:space:]]*(\[[^]]*\])*[[:space:]]*;.*$//; s/.*[^A-Za-z0-9_]([A-Za-z_][A-Za-z0-9_]*)$/\1/')
	grep -qxF "$name" "$TMP/def_c_vars" || continue
	printf '%s\t%s\t%s\n' "$hdr" "$name" "$decl" >> "$TMP/h_vars"
done < "$TMP/h_externs"
nvar=$(grep -c . "$TMP/h_vars" || true)
for hdr in $(cut -f1 "$TMP/h_vars" | sort -u); do
	# A header that does not build alone from C++ is the cheaders suite's
	# business, not a linkage finding.
	printf '#include "%s"\n' "$hdr" > "$TMP/vprobe.cpp"
	g++ -std=c++17 -DNDEBUG -DPCSX2_CORE -msse4.1 $INC -fsyntax-only "$TMP/vprobe.cpp" 2>/dev/null || continue
	{
		printf '#include "%s"\nextern "C" {\n' "$hdr"
		awk -F '\t' -v h="$hdr" '$1 == h { print $3 }' "$TMP/h_vars"
		printf '}\n'
	} > "$TMP/vprobe.cpp"
	g++ -std=c++17 -DNDEBUG -DPCSX2_CORE -msse4.1 $INC -fsyntax-only "$TMP/vprobe.cpp" 2>/dev/null && continue
	awk -F '\t' -v h="$hdr" '$1 == h { print $2 "\t" $3 }' "$TMP/h_vars" |
	while IFS="$(printf '\t')" read -r name decl; do
		printf '#include "%s"\nextern "C" {\n%s\n}\n' "$hdr" "$decl" > "$TMP/vprobe.cpp"
		g++ -std=c++17 -DNDEBUG -DPCSX2_CORE -msse4.1 $INC -fsyntax-only "$TMP/vprobe.cpp" 2>/dev/null && continue
		echo "  FAIL: $(echo "$hdr" | sed "s|^$ROOT/||") declares C's $name with C++ linkage"
	done
done > "$TMP/h_varfail"
[ -s "$TMP/h_varfail" ] && { cat "$TMP/h_varfail"; rdbad=1; }
[ "$rdbad" = 0 ] && echo "  ok ($nvar header declarations)" || bad=1

echo
echo "== every C function a shared header declares has C linkage in C++ =="
# The third check only sees calls the core's C++ units make today. A
# header that declares a C unit's functions without extern "C" passes it
# until the first C++ caller -- smap.h did, when smap.c became C and only
# the smaprx harness called it. So every header a C unit includes is
# included again from C++, each C function it names has its address
# taken there, and a mangled reference in the probe is the bug.
for f in $(find "$ROOT/pcsx2" -name '*.c' | grep -vE "$SKIP"); do
	gcc -std=gnu89 -msse4.1 $INC -MM "$f" 2>/dev/null || true
done | tr ' \\' '\n\n' | grep '\.h$' | grep -v libretro-common | sort -u > "$TMP/c_headers"
hbad=0
while read -r hdr; do
	[ -n "$hdr" ] || continue
	names=$(grep -oE '\b[A-Za-z_][A-Za-z0-9_]*[[:space:]]*\(' "$hdr" | tr -d ' \t(' | sort -u |
	        comm -12 - "$TMP/def_c_text")
	[ -n "$names" ] || continue
	{
		printf '#include "%s"\n' "$hdr"
		for n in $names; do printf 'void* probe_%s(void) { return (void*)&%s; }\n' "$n" "$n"; done
	} > "$TMP/hprobe.cpp"
	# One probe for the header; where it does not build (a name the header
	# only mentions, an overload) one per name, so the rest are still seen.
	if g++ -std=c++17 -DNDEBUG -DPCSX2_CORE -msse4.1 $INC -w -c "$TMP/hprobe.cpp" -o "$TMP/hprobe.o" 2>/dev/null; then
		nm "$TMP/hprobe.o" | awk '$1 == "U" { print $2 }' > "$TMP/hprobe.u"
	else
		: > "$TMP/hprobe.u"
		for n in $names; do
			printf '#include "%s"\nvoid* probe_%s(void) { return (void*)&%s; }\n' "$hdr" "$n" "$n" > "$TMP/hprobe.cpp"
			g++ -std=c++17 -DNDEBUG -DPCSX2_CORE -msse4.1 $INC -w -c "$TMP/hprobe.cpp" -o "$TMP/hprobe.o" 2>/dev/null &&
				nm "$TMP/hprobe.o" | awk '$1 == "U" { print $2 }' >> "$TMP/hprobe.u"
		done
	fi
	for n in $names; do
		if grep -q "^_Z${#n}${n}" "$TMP/hprobe.u"; then
			echo "  FAIL: $(echo "$hdr" | sed "s|^$ROOT/||") declares C's $n with C++ linkage"
			hbad=1
		fi
	done
done < "$TMP/c_headers"
[ "$hbad" = 0 ] && echo "  ok ($(grep -c . "$TMP/c_headers") headers)" || bad=1

echo
[ "$bad" = 0 ] || exit 1
echo "PASS: the C and C++ halves agree on linkage"
