#!/bin/sh
# Distinct authored mip colors and a striped direct-color base distinguish
# level zero from both authored and automatically generated lower levels.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}
LIBS=-ldl
CORE=${LRPS2_CORE:-$ROOT/pcsx2_libretro.so}
case "$(uname -s)" in
 MINGW*|MSYS*|CYGWIN*) LIBS=; CORE=${LRPS2_CORE:-$ROOT/pcsx2_libretro.dll} ;;
 Darwin) LIBS=; CORE=${LRPS2_CORE:-$ROOT/pcsx2_libretro.dylib} ;;
esac
"$CC" -std=c99 -O2 -I "$ROOT/libretro/libretro-common/include" \
 "$ROOT/tests/swdraw/main.c" $LIBS -o "$TMP/swdraw"
"$CC" -std=c99 -O2 -I "$ROOT/libretro/libretro-common/include" \
 -I "$ROOT/3rdparty/vulkan-headers/include" \
 "$ROOT/tests/vknegotiate/main.c" $LIBS -o "$TMP/harness"
if [ ! -f "$CORE" ]; then
 echo 'skip: Force Texture LOD0 live checks need LRPS2_CORE'
 exit 0
fi
for fixture in mip_shaded mip_direct; do
 "$TMP/swdraw" --bios "$TMP/$fixture.bin" "$fixture"
 for renderer in Vulkan 'Software (HW)' paraLLEl-GS; do
  # GSdx's v1 frontend and paraLLEl-GS's required v2 frontend exercise
  # the same renderer draws; extension negotiation is tested elsewhere.
  mode=v1
  [ "$renderer" != paraLLEl-GS ] || mode=v2
  for force in disabled enabled; do
   if [ "$fixture" = mip_shaded ]; then
    expected=80405060
    [ "$force" != enabled ] || expected=80102030
   else
    expected=8000ff00
    [ "$force" != enabled ] || expected=800000ff
   fi
   scratch="$TMP/$fixture-$renderer-$force"
   mkdir -p "$scratch"
   VN_RENDERER="$renderer" VN_FRAMES=60 VN_IDLE_BIOS=1 \
    LRPS2_BIOS="$TMP/$fixture.bin" VN_EXPECT_RUN="$expected" \
    VN_OPTIONS="pcsx2_pgs_disable_mipmaps=$force" \
    "$TMP/harness" "$CORE" "$scratch" "$mode"
  done
  if [ "$fixture" = mip_direct ]; then
   # A frontend can edit a restart-only option while the core runs.
   # Keep the startup choice until the content/core is restarted.
   for initial in disabled enabled; do
    changed=enabled
    expected=8000ff00
    if [ "$initial" = enabled ]; then changed=disabled; expected=800000ff; fi
    scratch="$TMP/restart-$renderer-$initial"
    mkdir "$scratch"
    VN_RENDERER="$renderer" VN_FRAMES=60 VN_IDLE_BIOS=1 \
     LRPS2_BIOS="$TMP/$fixture.bin" VN_EXPECT_RUN="$expected" \
     VN_OPTIONS="pcsx2_pgs_disable_mipmaps=$initial" \
     VN_OPTIONS_AT="30:pcsx2_pgs_disable_mipmaps=$changed" \
     "$TMP/harness" "$CORE" "$scratch" "$mode"
   done
  fi
 done
 # A forced trilinear setting must not generate lower levels behind an
 # explicit LOD0 request. Test the direct-color path that can do this.
 if [ "$fixture" = mip_direct ]; then
  mkdir "$TMP/forced"
  VN_RENDERER=Vulkan VN_FRAMES=60 VN_IDLE_BIOS=1 \
   LRPS2_BIOS="$TMP/$fixture.bin" VN_EXPECT_RUN=800000ff \
   VN_OPTIONS='pcsx2_pgs_disable_mipmaps=enabled;pcsx2_trilinear_filtering=Trilinear (Forced)' \
   "$TMP/harness" "$CORE" "$TMP/forced" v1
 fi
done
echo 'Force Texture LOD0: authored mips, generated mips, restart-only changes and all three renderers passed'
