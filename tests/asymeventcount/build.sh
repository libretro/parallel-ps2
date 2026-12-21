#!/bin/sh
# libretro-common's retro_asym_eventcount (the GS ring's and the VU1
# worker's wait): no lost wakeup under a producer that notifies a waiter
# in every window, both protocols, untimed and timed waits; again under
# ThreadSanitizer. A variant that arms the waiter in prepare_wait (wake
# once per registration, the obvious way) must lose a wakeup here.
set -e
DIR=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$DIR/../.." && pwd)
LC="$ROOT/libretro/libretro-common"
TMP=${TMPDIR:-/tmp}/asymeventcount.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
SRC="$LC/rthreads/rthreads.c $LC/rthreads/retro_eventcount.c $LC/rthreads/retro_procbarrier.c"
build() { # output, eventcount source, extra flags
	${CC:-cc} -O2 -g -std=gnu89 -Wall $3 -DHAVE_THREADS -I "$LC/include" \
		-o "$TMP/$1" "$DIR/main.c" "$2" $SRC -lpthread
}

build asymeventcount "$LC/rthreads/retro_asym_eventcount.c" "${SANFLAGS:-}"
"$TMP/asymeventcount" 3

# arm in prepare_wait, commit_wait only rechecks the epoch
sed -e 's|^   retro_atomic_store_relaxed_int(&ec->armed, 1);$||' \
    -e 's|^      retro_atomic_fetch_add_int(&ec->waiters, 1);$|      retro_atomic_fetch_add_int(\&ec->waiters, 1); retro_atomic_store_relaxed_int(\&ec->armed, 1);|' \
    "$LC/rthreads/retro_asym_eventcount.c" > "$TMP/broken.c"
cmp -s "$TMP/broken.c" "$LC/rthreads/retro_asym_eventcount.c" && { echo "  FAIL: the broken variant is not broken"; exit 1; }
build asymeventcount_broken "$TMP/broken.c" ""
if "$TMP/asymeventcount_broken" 20 > "$TMP/broken.log" 2>&1; then
	echo "  FAIL: arming in prepare_wait lost no wakeup; the test has stopped catching it"
	exit 1
fi
grep "lost wakeup" "$TMP/broken.log" | head -1
echo "  ok: arming in prepare_wait loses a wakeup, as it must"

build asymeventcount_tsan "$LC/rthreads/retro_asym_eventcount.c" "-fsanitize=thread"
"$TMP/asymeventcount_tsan" 1 | tail -1
