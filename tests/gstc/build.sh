#!/bin/sh
# Built as C89, like the core's C, and run.
#
# readback_retire : a readback region is retired only once the readback ran.
# upload_dirty    : an EE upload into a target at another buffer width marks
#                   exactly the target pixels it wrote.
# target_budget   : over the target budget, what goes is what the game can no
#                   longer read, never the live set.
# hash_keep       : a GS reset or state load keeps the hash cache, which is
#                   found by content, and uploads only what changed.
# zwrite_colour   : a constant depth write into a colour target's pages
#                   reaches the colour target as what the Z wrote.
# drop_writeback  : a target leaving the cache leaves what it drew in local
#                   memory, never over newer pixels.
# park_flush      : a target parked by age reaches local memory before
#                   anything reads what it drew.
# source_trim     : a frame ends with no more sources than the cache keeps,
#                   the oldest gone, never one the frame used.
# shuffle_relayout: a 16-bit shuffle at another width moves a 32-bit
#                   target's pages first, never those of the target the
#                   draw's texture comes from.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/readback_retire" "$DIR/readback_retire.c" 
"$DIR/readback_retire"
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/upload_dirty" "$DIR/upload_dirty.c"
"$DIR/upload_dirty"
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/target_budget" "$DIR/target_budget.c"
"$DIR/target_budget"
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/hash_keep" "$DIR/hash_keep.c"
"$DIR/hash_keep" "$ROOT/pcsx2/GS/Renderers/HW/GSRendererHW.cpp" \
	"$ROOT/pcsx2/GS/Renderers/HW/GSTextureCache.cpp" "$ROOT/pcsx2/GS/Renderers/HW/GSTCSourceMap.c"
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/zwrite_colour" "$DIR/zwrite_colour.c"
"$DIR/zwrite_colour"
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/drop_writeback" "$DIR/drop_writeback.c"
"$DIR/drop_writeback"
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/park_flush" "$DIR/park_flush.c"
"$DIR/park_flush"
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/source_trim" "$DIR/source_trim.c"
"$DIR/source_trim"
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/shuffle_relayout" "$DIR/shuffle_relayout.c"
"$DIR/shuffle_relayout" "$ROOT/pcsx2/GS/Renderers/HW/GSRendererHW.cpp" \
	"$ROOT/pcsx2/GS/Renderers/HW/GSTextureCache.cpp"
