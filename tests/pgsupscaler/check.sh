#!/bin/sh
# check.sh LOG WIDTH: what a run of swdraw's moving_mesh told an upscaler
# that wants frames WIDTH across (upscaler_host.h), against what moves in
# it. Shared by tests/pgsupscaler (Vulkan) and tests/pgsd3d12.
# The points asked for: AT below.
#   sh check.sh --at WIDTH    says them
W=$2
AT="$((280 * W / 640)),$((224 * W / 640));$((380 * W / 640)),$((224 * W / 640));$((30 * W / 640)),$((30 * W / 640));$((160 * W / 640)),$((150 * W / 640))"
if [ "$1" = --at ]; then
	echo "$AT"
	exit 0
fi
tr -d '\r' < "$1" | grep '^  upscaler [0-9]*: ' | sed 's/[(),:]/ /g' | awk -v w="$W" '
function abs(v) { return v < 0 ? -v : v }
function bad(why) { print "  FAIL: frame " $2 ": " why; failed = 1 }
# the eight frames of the first round: each moves on from the one before
$2 >= 4 && $2 <= 9 {
	n++
	k = w / 640
	if ($0 !~ /motion/) { bad("no inputs"); next }
	if ($3 != w "x" w * 7 / 10) bad("drawn at " $3)
	for (i = 1; i <= NF; i++) {
		if ($i == "edges") { edges = $(i + 1) }
		if ($i == "jitter") { jx = $(i + 1); jy = $(i + 2) }
		if ($i == "flags") { flags = $(i + 1); p = i + 2 }
		if ($i == "of") mask = $(i + 1)
	}
	if (edges != 0) bad(edges " pixels with a depth and no colour, or the other way round")
	if (abs(jx) > 0.5 || abs(jy) > 0.5) bad("jitter " jx " " jy)
	if (jx != 0 || jy != 0) jittered++
	if (!((jx " " jy) in seen)) { seen[jx " " jy] = 1; offsets++ }
	if (flags != 2) bad("flags " flags)
	if (abs(mask / (k * k) - 1600) > 50) bad("translucent on " mask)
	# each point: x y, then how far it moved
	if (abs($(p + 2)) + abs($(p + 3)) > 0.001) bad("the still triangle moves by " $(p + 2) " " $(p + 3))
	if ($(p + 6) < 6 * k || $(p + 6) > 11 * k || abs($(p + 7)) > 0.1 * k) bad("the mesh moves by " $(p + 6) " " $(p + 7))
	if (abs($(p + 10)) + abs($(p + 11)) > 0.001) bad("the text moves by " $(p + 10) " " $(p + 11))
	if ($(p + 14) > -2 * k || $(p + 15) > -3 * k) bad("the corner of the mesh moves by " $(p + 14) " " $(p + 15))
}
END {
	if (n != 6) { print "  FAIL: " n + 0 " frames of 6"; failed = 1 }
	if (jittered < 5 || offsets < 5) { print "  FAIL: " jittered + 0 " frames jittered, by " offsets + 0 " offsets"; failed = 1 }
	exit failed
}'
