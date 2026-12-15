#!/bin/sh
# Run every suite under tests/ and summarise.
#
# The suites fall into two groups. Six score the emulator against console
# captures and need a checkout to compare against:
#
#   PS2AUTOTESTS=/path/to/ps2autotests   (ee, fpu, iop, mmi, vif, vu)
#   PS1TESTS=/path/to/ps1-tests          (iop: the GTE and MDEC oracles)
#
#     git clone https://github.com/unknownbrackets/ps2autotests
#     git clone https://github.com/JaCzekanski/ps1-tests
#
# Without those the capture-backed suites skip rather than fail, so this
# is still worth running with neither set -- the rest do not need them.
#
# SANITIZER is passed through, so
#
#   SANITIZER=undefined sh tests/run-all.sh
#
# builds everything with UBSan. Do a clean build between sanitizers with
# different define sets rather than reusing objects.
#
# Suites run in parallel, JOBS at a time (default: one per processor).
#
# Exits non-zero if any suite does, and says which.
set -u

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
# Every directory with a build.sh, found rather than listed. A suite added
# to a hardcoded list by hand is a suite that silently stops running when
# someone forgets, and four had already stopped: gs, settings, cdvdread
# and mtvuring were all in the tree and none of them were in the list.
SUITES=$(for d in "$DIR"/*/build.sh; do
	[ -f "$d" ] || continue
	b=${d%/build.sh}
	printf '%s ' "${b##*/}"
done)

# The suites run side by side, one per processor (JOBS overrides it;
# JOBS=1 runs them one at a time). One after another they took hours:
# clinkage alone compiles every C unit several times. Each suite's output
# goes to its own log, printed whole, in suite order, once all are done,
# so the output reads as before; a line marks each one as it finishes.
JOBS=${JOBS:-$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 1)}

# The longest suites start first, longest first (as measured on a
# two-processor runner): started where they fall in the list, the last
# of them ran on its own for most of an hour after the rest were done.
# A name no longer in the tree is passed over; one not named here starts
# after these, in list order.
LONGEST="vknegotiate swisa pgsgolden clinkage pgs pgspipelines cheaders vkpipewarm gspresent gsraster gsblock stackframe mvuexec switch2shape glnegotiate ringheap gsstate"
ORDER=""
for s in $LONGEST; do
	case " $SUITES " in *" $s "*) ORDER="$ORDER $s" ;; esac
done
for s in $SUITES; do
	case " $LONGEST " in *" $s "*) ;; *) ORDER="$ORDER $s" ;; esac
done
LOGS=$(mktemp -d "${TMPDIR:-/tmp}/run-all.XXXXXX")
trap 'rm -rf "$LOGS"' EXIT

printf '%s\n' $ORDER | xargs -P "$JOBS" -I{} sh -c '
	t0=$(date +%s)
	sh "$1/$2/build.sh" > "$3/$2.log" 2>&1
	rc=$?
	echo $rc > "$3/$2.rc"
	echo "finished $2: $([ $rc = 0 ] && echo ok || echo FAILED) ($(( $(date +%s) - t0 ))s)"
' sh "$DIR" {} "$LOGS"

failed=""
ran=""

for s in $SUITES; do
	printf '\n======== %s ========\n' "$s"
	cat "$LOGS/$s.log" 2>/dev/null
	if [ "$(cat "$LOGS/$s.rc" 2>/dev/null)" = 0 ]; then
		ran="$ran $s"
	else
		failed="$failed $s"
	fi
done

printf '\n======== summary ========\n'
[ -n "$ran" ]     && printf 'passed: %s\n' "${ran# }"

if [ -n "$failed" ]; then
	printf 'FAILED: %s\n' "${failed# }"
	exit 1
fi

if [ -z "${PS2AUTOTESTS:-}" ]; then
	printf '\nPS2AUTOTESTS was not set, so the console-scored suites only\n'
	printf 'reported the checks that need no capture. Set it for the rest.\n'
fi
exit 0
