#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
LC="$ROOT/libretro/libretro-common"
CC=${CC:-cc}
SCRATCH=$(mktemp -d)
trap 'rm -rf "$SCRATCH"' EXIT HUP INT TERM
EXE= LIBS= COUNT= SANFLAGS=
case "$("$CC" -dumpmachine)" in *mingw*) EXE=.exe; LIBS=-lwinmm ;; esac
if [ -n "${SANITIZER:-}" ]; then
 SANFLAGS="-fsanitize=$SANITIZER -fno-omit-frame-pointer"
else
 case "$("$CC" -dumpmachine)" in *mingw*|*linux*) COUNT="-DTRACK_ALLOCS -Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc" ;; esac
fi
INC="-I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$LC/include"
for name in streams/file_stream vfs/vfs_implementation file/file_path file/file_path_io \
 string/stdstring string/rstrtod compat/compat_strl compat/fopen_utf8 encodings/encoding_utf \
 time/rtime file/retro_dirent compat/compat_fnmatch; do
 "$CC" -std=gnu89 -O1 -g -w $SANFLAGS -D__LIBRETRO__ $INC -c "$LC/$name.c" -o "$SCRATCH/$(echo "$name" | tr / _).o"
done
"$CC" -std=gnu89 -Wall -Wextra -Werror=declaration-after-statement -O1 -g $SANFLAGS $COUNT -D__LIBRETRO__ $INC \
 "$DIR/main.c" "$ROOT/pcsx2/CDVD/cdvd_reader.c" "$ROOT/pcsx2/CDVD/cdvd_flat.c" "$SCRATCH"/*.o -o "$SCRATCH/filter$EXE" $LIBS
"$SCRATCH/filter$EXE" "$SCRATCH"
"$CC" -std=gnu89 -Wall -Wextra -Werror=declaration-after-statement -O1 -g $SANFLAGS -D__LIBRETRO__ $INC \
 "$DIR/adapter.c" "$ROOT/pcsx2/CDVD/cdvd_dvd_video.c" -o "$SCRATCH/adapter$EXE"
"$SCRATCH/adapter$EXE"
