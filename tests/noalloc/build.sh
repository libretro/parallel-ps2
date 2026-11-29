#!/bin/sh
# No allocations during play in the draw paths: the storage a draw uses is
# made when the renderer is, and kept. This fails on an allocation in any
# function of these sources but the few that make the renderer (the
# allowed list below), naming the function. The negative case checks a
# stray allocation is caught.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

# The draw paths, and in each the functions that make the renderer
FILES="
pcsx2/GS/Renderers/HW/GSRendererHWCPU.c:gs_renderer_hw_cpu_init
pcsx2/GS/Renderers/HW/GSRendererHWMultiISA.c:gs_renderer_hw_sw_rasterizer_make
pcsx2/GS/Renderers/HW/GSRendererHW.cpp:gs_renderer_hw_create,GSRendererHW::GSRendererHW
"

PATTERN='(^|[^A-Za-z0-9_])((malloc|calloc|realloc|memalign_alloc|aligned_alloc|_aligned_malloc|strdup)[[:space:]]*\\(|new[[:space:]]+[A-Za-z_]|[a-z_0-9]+_(new|new_empty|create)\\)?[[:space:]]*\\(|std::(vector|string|map|unordered_map|set|unordered_set|list|deque|make_unique|make_shared)([^A-Za-z0-9_]|$))|\\.(push_back|emplace_back|resize|reserve|insert|emplace)[[:space:]]*\\('

# file allowed: the hits outside the allowed functions, as file:line: function: text
scan() {
	awk -v pat="$PATTERN" -v allowed="$2" -v file="$3" '
	BEGIN { n = split(allowed, a, ","); for (i = 1; i <= n; i++) ok[a[i]] = 1; fn = "" }
	{
		line = $0
		# a definition starts at the left edge: its name before the (
		if (line ~ /^[A-Za-z_~]/ && line ~ /\(/ && line !~ /;[[:space:]]*$/ && line !~ /^(typedef|#)/) {
			head = line
			sub(/\(.*/, "", head)
			k = split(head, w, /[[:space:]*&]+/)
			fn = w[k]
			# (a C tier function: GS_SW(name))
			if (fn == "GS_SW") { t = line; sub(/^.*GS_SW\(/, "", t); sub(/\).*/, "", t); fn = t }
		}
		code = line
		sub(/\/\*.*\*\//, "", code)
		sub(/\/\/.*/, "", code)
		# (a comment line, not a store through a pointer)
		if (code ~ /^[[:space:]]*\*([[:space:]]|\/|$)/) code = ""
		if (fn != "" && !(fn in ok) && code ~ pat)
			printf "%s:%d: %s: %s\n", file, NR, fn, line
		if (line ~ /^}/) fn = ""
	}' "$1"
}

echo "== allocations during play in the draw paths =="
HITS=""
for e in $FILES; do
	f=${e%%:*}
	allowed=${e#*:}
	[ -f "$ROOT/$f" ] || { echo "  FAIL: $f is gone: take it off the list"; exit 1; }
	H=$(scan "$ROOT/$f" "$allowed" "$f")
	[ -n "$H" ] && HITS="$HITS$H
"
done
if [ -n "$HITS" ]; then
	printf '%s' "$HITS" | sed 's/^/  FAIL: /'
	echo "  make it with the renderer and keep it, rather than during play"
	exit 1
fi
echo "  none"

echo "== negative: a stray allocation is caught =="
mkdir -p "$DIR/.stray"
printf 'static int* s_p;\nvoid gs_renderer_hw_cpu_init(void)\n{\n\ts_p = malloc(4);\n}\n\nvoid draw(void)\n{\n\tint* p = (int*)malloc(4);\n}\n' > "$DIR/.stray/stray.c"
H=$(scan "$DIR/.stray/stray.c" gs_renderer_hw_cpu_init stray.c)
rm -rf "$DIR/.stray"
case "$H" in
	"stray.c:9: draw: "*) echo "  caught: $H" ;;
	*) echo "  FAIL: the scan missed or misplaced it: '$H'"; exit 1 ;;
esac
echo "noalloc: ok"
