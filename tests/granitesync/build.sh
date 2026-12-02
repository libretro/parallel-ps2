#!/bin/sh
# Granite's C pools, of fences and semaphores (sync_pool.c) and of command
# buffers (cmd_pool.c), on counting entry points: plain, and with
# ASan/UBSan. C89; runnable from ANY directory and
# under MSYS2 MINGW64.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
G="$ROOT/pcsx2/GS/parallel-gs/Granite/vulkan"
INC="-I$G -I$ROOT/pcsx2/GS/Renderers/Vulkan -isystem $ROOT/3rdparty/vulkan-headers/include"
case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) EXE=.exe ;;
  *)                    EXE="" ;;
esac
build() { # output, flags
	"$CC" -std=c89 -pedantic -Wall -Wextra -Wno-long-long -Werror=declaration-after-statement $2 $INC \
		-o "$DIR/$1$EXE" "$DIR/main.c" "$G/sync_pool.c" "$G/cmd_pool.c"
}
build granitesync "-O2 -g ${SANFLAGS:-}"
"$DIR/granitesync$EXE"
if [ "$EXE" = "" ] && [ -z "${SANFLAGS:-}" ]; then
	build granitesync_san "-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all"
	"$DIR/granitesync_san"
fi
