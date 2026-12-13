#!/bin/sh
set -eu
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
if ! command -v "${GLSLC:-glslc}" >/dev/null 2>&1; then echo "pgsfeedbackfirst: skipped GPU test (no glslc)"; exit 0; fi
python3 "$DIR/shader.py" "$ROOT/pcsx2/GS/parallel-gs/gs/shaders/sampler_feedback.comp" "$TMP/test.comp"
"${GLSLC:-glslc}" -O --target-env=vulkan1.1 "$TMP/test.comp" -o "$TMP/test.spv"
python3 "$DIR/shader.py" --check "$TMP/test.spv"
if command -v spirv-val >/dev/null 2>&1; then spirv-val --target-env vulkan1.1 "$TMP/test.spv"; fi
LIBS=-lvulkan
case "$(uname -s)" in Linux) LIBS=-l:libvulkan.so.1 ;; esac
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) LIBS=-lvulkan-1 ;; esac
${CC:-cc} -O2 -std=gnu89 -Wall -Wextra -Werror=declaration-after-statement -isystem "$ROOT/3rdparty/vulkan-headers/include" -c "$DIR/main.c" -o "$TMP/main.o"
if ${CC:-cc} "$TMP/main.o" $LIBS -o "$TMP/test" 2>"$TMP/link.log"; then
 if "$TMP/test" "$TMP/test.spv"; then :; else
  status=$?; [ "$status" = 77 ] || exit "$status"
  echo "pgsfeedbackfirst: skipped GPU execution (no core Vulkan 1.2 BDA device)"
 fi
else
 echo "pgsfeedbackfirst: skipped GPU execution (Vulkan loader link unavailable)"
 cat "$TMP/link.log"
fi
sh "$ROOT/tests/pgs/shaderbank_build.sh" check sampler_feedback
