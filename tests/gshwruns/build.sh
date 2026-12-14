#!/bin/sh
# RenderRuns' run loop (GSRendererHW.cpp) held to the one before it
# (loop_ref.inc, cut verbatim by extract.py): what each run hands the
# device must match byte for byte.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
T="$ROOT/tests/gshwruns"
CC=${CC:-cc}
CXX=${CXX:-c++}
O=${TMPDIR:-/tmp}/gshwruns.$$
mkdir -p "$O"
trap 'rm -rf "$O"' EXIT
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$ROOT/common/include -I$ROOT/libretro/libretro-common/include -I$ROOT/3rdparty -I$ROOT/3rdparty/include -I$T"
python3 "$T/extract.py" "$ROOT/pcsx2/GS/Renderers/HW/GSRendererHW.cpp" > "$O/loop_new.inc"
$CXX -std=c++20 -O2 -w $INC -DRUNS_NS=runs_ns_old -DRUNS_FN=runs_old "-DRUNS_LOOP=\"$T/loop_ref.inc\"" -c "$T/runs.cpp" -o "$O/old.o"
$CXX -std=c++20 -O2 -w $INC -DRUNS_NS=runs_ns_new -DRUNS_FN=runs_new "-DRUNS_LOOP=\"$O/loop_new.inc\"" -c "$T/runs.cpp" -o "$O/new.o"
$CC -std=gnu89 -O2 -Wall -Wdeclaration-after-statement $INC -c "$T/main.c" -o "$O/main.o"
$CXX "$O/main.o" "$O/old.o" "$O/new.o" -o "$O/gshwruns"
"$O/gshwruns" ${GSHWRUNS_N:-}
