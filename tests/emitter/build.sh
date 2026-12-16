#!/bin/sh
# The C emitter macros against GNU as.
#
# The old oracle.cpp compared the C++ emitter against these macros; the
# C++ side has been removed, so this compares them against an external
# assembler instead. Needs `as` and `objdump`, and skips without them.
#
# Usage: sh tests/emitter/build.sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
SANFLAGS="${SANFLAGS:-}"
[ -n "$SANITIZER" ] && SANFLAGS="-fsanitize=$SANITIZER"

# The BD operands come from the real EE compiler, not a copied expression.
# Original signed shifts must fail; neither a same-result constant nor a
# native JIT test can establish that the C expression has defined behavior.
bd_mask_test() (
   BD_TMP=$(mktemp -d "${TMPDIR:-/tmp}/emitter-bd-mask.XXXXXX")
   trap 'rm -rf "$BD_TMP"' EXIT HUP INT TERM
   python3 - "${BD_MASK_SOURCE:-$ROOT/pcsx2/x86/ix86-32/iR5900-32.c}" "$BD_TMP" <<'PY_BD'
import json, mmap, re, sys
from pathlib import Path
source = Path(sys.argv[1])
with source.open('rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
    pattern = rb'xe_and32_mi\s*\(\s*&cpuRegs\.CP0\.n\.Cause\s*,\s*([^;]+?)\s*\);\s*/\*\s*BD\s*\*/'
    found = list(re.finditer(pattern, data))
    if len(found) != 2:
        raise SystemExit('bdmask: expected both delay-compiler BD masks')
    expressions = [m.group(1).decode('ascii') for m in found]
    lines = [data[:m.start(1)].count(b'\n') + 1 for m in found]
for variant in ('source', 'negative0', 'negative1'):
    text = ['/* Exact source operands; negative variants restore one signed shift. */']
    for i, expression in enumerate(expressions):
        if variant == 'negative' + str(i):
            expression = '~(1 << 31)'
        text += ['#line %d %s' % (lines[i], json.dumps(str(source))),
                 'static uint32_t bd_mask_%d(void) { return %s; }' % (i, expression)]
    (Path(sys.argv[2]) / (variant + '.h')).write_text('\n'.join(text) + '\n')
PY_BD
   echo "== EE delay compiler BD mask C semantics =="
   ${CC:-cc} -std=c89 -pedantic -Wall -Wextra -Werror -DTEST_EE_BD_MASK \
      -I "$BD_TMP" -fsyntax-only "$DIR/reach.c"
   for variant in source negative0 negative1; do
      # Always check signed-shift UB, even when the surrounding lane selects
      # a different sanitizer. Negative controls use UBSan alone.
      FLAGS=""
      [ "$variant" = source ] && FLAGS="$SANFLAGS"
      # Keep the source C89-compatible; use C11 signed-shift rules for
      # UBSan, as in the modern GNU C mode used by the core build.
      ${CC:-cc} -std=c11 -pedantic -Wall -Wextra -Werror -O1 $FLAGS \
         -fsanitize=undefined -fno-sanitize-recover=all \
         -DTEST_EE_BD_MASK "-DBD_MASK_HEADER=\"$variant.h\"" -I "$BD_TMP" \
         "$DIR/reach.c" -o "$BD_TMP/$variant"
      if [ "$variant" = source ]; then
         UBSAN_OPTIONS=halt_on_error=1 "$BD_TMP/$variant"
      else
         if UBSAN_OPTIONS=halt_on_error=1 "$BD_TMP/$variant" >"$BD_TMP/out" 2>"$BD_TMP/err"; then
            echo "bdmask: signed-shift negative control unexpectedly passed"
            exit 1
         fi
         grep -q 'runtime error: left shift of 1 by 31 places cannot be represented' "$BD_TMP/err"
         [ "$(grep -c 'runtime error:' "$BD_TMP/err")" = 1 ]
         echo "bdmask: $variant rejected for signed-shift UB"
      fi
   done
)
bd_mask_test
[ "${BD_MASK_ONLY:-0}" = 1 ] && exit 0

echo "== C emitter macros vs GNU as =="
${CXX:-c++} -std=c++17 -O1 -w $SANFLAGS \
	-I "$ROOT" -I "$ROOT/common" -I "$ROOT/common/include" \
	-I "$ROOT/pcsx2" -I "$ROOT/3rdparty/include" \
	-I "$ROOT/libretro/libretro-common/include" \
	-o "$DIR/emitter_hwas" "$DIR/hwas.cpp"
"$DIR/emitter_hwas"

echo "== branch and call reach =="
ALIGNSAN=""
if echo 'int main(void){return 0;}' | ${CC:-cc} -x c -fsanitize=alignment \
	-fno-sanitize-recover=alignment -o /dev/null - 2>/dev/null; then
	ALIGNSAN="-fsanitize=alignment -fno-sanitize-recover=alignment"
fi
${CC:-cc} -std=c89 -pedantic -Wno-long-long -Wall -Wno-unused-function -O1 $SANFLAGS $ALIGNSAN \
	-I "$ROOT" -o "$DIR/emitter_reach" "$DIR/reach.c"
"$DIR/emitter_reach"

echo "== the Win64 frame keeps xmm6-xmm15 =="
${CC:-cc} -std=gnu89 -Wall -Wno-unused-function -O1 -mno-red-zone $SANFLAGS \
	-I "$ROOT" -o "$DIR/emitter_frame" "$DIR/frame.c"
"$DIR/emitter_frame"
${CC:-cc} -std=gnu89 -Wall -Wno-unused-function -O1 -mno-red-zone -DXE_FRAME_WIN64=0 \
	-I "$ROOT" -o "$DIR/emitter_frame_sysv" "$DIR/frame.c"
if "$DIR/emitter_frame_sysv" > /dev/null; then
	echo "  FAIL: the SysV frame kept xmm6-xmm15 too; the check sees no clobber"
	exit 1
fi
echo "  ok: the SysV frame, which keeps none, fails it"

# The scalar IOP frame preserves nonvolatile XMMs by leaving them untouched.
${CC:-cc} -std=gnu89 -Wall -Wno-unused-function -O1 -mno-red-zone $SANFLAGS \
 -DTEST_SCALAR_FRAME -I "$ROOT" -o "$DIR/emitter_frame" "$DIR/frame.c"
"$DIR/emitter_frame"
