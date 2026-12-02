#!/bin/sh
# pinned_glslc.sh DIR: builds the glslc the bank's "pinned" modules were
# built with (shaderbank_build.sh) into DIR/build/glslc/glslc. Needs git,
# cmake, ninja and python3; takes a while, so CI keeps DIR cached.
set -e
D=${1:?usage: $0 DIR}
mkdir -p "$D"
cd "$D"
# get <url> <dir> <commit>
get() {
	[ -d "$2/.git" ] || git clone -q "$1" "$2"
	git -C "$2" fetch -q origin "$3"
	git -C "$2" checkout -q "$3"
	# glslc --version names each with git describe: whole hashes, as
	# shaderbank_build.sh checks for.
	git -C "$2" config core.abbrev 40
}
get https://github.com/google/shaderc shaderc 42c364eb27982ecfc9e00e384df205730e65b90c
get https://github.com/KhronosGroup/glslang shaderc/third_party/glslang 8f79344bdb5c151b450462e35283a731c4a0f158
get https://github.com/KhronosGroup/SPIRV-Tools shaderc/third_party/spirv-tools 556c7ca95c6a309278c6cee98129d573827a05b4
get https://github.com/KhronosGroup/SPIRV-Headers shaderc/third_party/spirv-headers 00898b201b4153d7198c3e0134dbf953c83bbfd7
cmake -S shaderc -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHADERC_SKIP_TESTS=ON \
	-DSHADERC_SKIP_EXAMPLES=ON -DSHADERC_SKIP_COPYRIGHT_CHECK=ON -DSPIRV_SKIP_TESTS=ON > /dev/null
ninja -C build glslc_exe > /dev/null
build/glslc/glslc --version | head -n 1
