#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
case $(uname -s) in
 Linux) vulkan='-l:libvulkan.so.1' ;;
 *) echo 'rr5mirror: skip (Linux Vulkan loader required)'; exit 0 ;;
esac
${CC:-cc} -std=gnu89 -Wall -Wextra -Werror -Wno-missing-field-initializers \
 -I"$root/3rdparty/vulkan-headers/include" "$root/tests/rr5mirror/main.c" \
 "$vulkan" -o "$tmp/test"
"$tmp/test"
