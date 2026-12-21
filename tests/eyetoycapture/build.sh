#!/bin/sh
# The EyeToy's camera and microphone interfaces: which versions
# eyetoy-frontend.c asks a frontend for, what it falls back to on one
# that knows only version 1, and what it tells the player when the
# frontend gives nothing (see main.c). Runnable from any directory.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
CC=${CC:-cc}
E="$ROOT/pcsx2/USB/usb-eyetoy"
L="$ROOT/libretro/libretro-common"
INC="-I$E -I$ROOT -I$ROOT/pcsx2 -I$ROOT/common -I$L/include"
"$CC" -std=gnu99 -O1 -g -Wall -Werror=implicit-function-declaration $INC -o "$DIR/eyetoycapture" \
	"$DIR/main.c" "$E/eyetoy-frontend.c" "$E/cam-frame.c" "$E/cam-jpeg.c" "$E/jo_mpeg.c" \
	"$L/compat/compat_strl.c" -lpthread -lm
"$DIR/eyetoycapture"
