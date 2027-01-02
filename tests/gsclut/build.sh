#!/bin/sh
# Built as C89, like the core's C, and run.
#
# clut_bank_clamp  : the GPU palette copy against the CPU palette reader.
# clut_from_target : palettes the GPU drew, read from the target holding
#                    them: the sampled copy at scale, which target serves,
#                    and the load's CBP.
# clut_load_sync   : a CLUT load the GPU palette path will not take reads
#                    what the GPU drew.
# clut_invalidate  : a write marks the CLUT stale wherever the loader
#                    reads, CSM1 and CSM2 (this one links GS/GSClut.c).
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/clut_bank_clamp" "$DIR/clut_bank_clamp.c" 
"$DIR/clut_bank_clamp"
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/clut_from_target" "$DIR/clut_from_target.c" -lm
"$DIR/clut_from_target"
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/clut_load_sync" "$DIR/clut_load_sync.c"
"$DIR/clut_load_sync"
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
LC="$ROOT/libretro/libretro-common"
ARCH=""
case "$(${CC:-cc} -dumpmachine 2>/dev/null)" in x86_64*|i?86*) ARCH="-msse4.1" ;; esac
${CC:-cc} -std=gnu89 -Wall -Wextra -Wno-unused-parameter -Werror=declaration-after-statement -O2 -g $ARCH $SANFLAGS \
	-I"$ROOT" -I"$ROOT/pcsx2" -I"$ROOT/common" -I"$ROOT/common/include" -I"$ROOT/3rdparty/include" -I"$LC/include" \
	-o "$DIR/clut_invalidate" "$DIR/clut_invalidate.c" "$ROOT/pcsx2/GS/GSClut.c" "$ROOT/pcsx2/GS/GSOffset.c" \
	"$ROOT/pcsx2/GS/GSPsm.c" "$ROOT/pcsx2/GS/GSTables.c" "$LC/memmap/memalign.c"
"$DIR/clut_invalidate"
