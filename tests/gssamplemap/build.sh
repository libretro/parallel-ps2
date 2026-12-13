#!/bin/sh
# Built as C89, like the core's C, and run.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-o "$DIR/native_grid" "$DIR/native_grid.c" -lm
"$DIR/native_grid"
${CC:-cc} -std=c89 -pedantic -Wall -Wextra -O2 -g $SANFLAGS \
	-I"$DIR/../../pcsx2/GS/Renderers/HW" \
	-o "$DIR/half_rows" "$DIR/half_rows.c" "$DIR/../../pcsx2/GS/Renderers/HW/GSSpriteSnap.c" -lm
"$DIR/half_rows"

${CC:-cc} -std=c89 -pedantic-errors -Wall -Wextra -Werror -O2 $SANFLAGS \
	-I"$DIR/../../pcsx2/GS/Renderers/HW" \
	-o "$DIR/perspective" "$DIR/perspective.c" -lm
"$DIR/perspective"
