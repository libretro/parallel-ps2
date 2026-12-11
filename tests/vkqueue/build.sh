#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d "${TMPDIR:-/tmp}/vkqueue.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
python3 - "${VKQUEUE_SOURCE:-$ROOT/pcsx2/GS/Renderers/Vulkan/GSDeviceVK.c}" "$TMP/body.inc" <<'PY'
import sys
from pathlib import Path
s=Path(sys.argv[1]).read_text()
a=s.index('static VkPipeline vkd_get_tfx_pipeline_missed(gs_device_vk* dev, const gs_vk_pipeline_selector* p)\n{')
b=s.index('\n/* ==== the driver',a)
Path(sys.argv[2]).write_text(s[a:b])
PY
CC=${CC:-cc}
EXE=; RUN=; STATIC=
case "$("$CC" -dumpmachine)" in
 *mingw*) EXE=.exe; STATIC=-static; RUN=${WINE:-wine} ;;
 aarch64*) [ "$(uname -m)" = aarch64 ] || RUN="${QEMU:-qemu-aarch64} -L /usr/aarch64-linux-gnu" ;;
esac
"$CC" -std=c89 -pedantic -Wall -Wextra -Werror -O2 $STATIC -I"$TMP" "$DIR/driver.c" -o "$TMP/test$EXE"
$RUN "$TMP/test$EXE"
