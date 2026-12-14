#!/bin/sh
# emu_hot (pcsx2/HotConfig.h) mirrors the EE settings the hot paths test
# -- vtlb's memory access paths, the interpreter's branches, the event
# test -- so they read one word instead of calling into EmuConfig. A
# mirror is only right while every write to what it mirrors is followed
# by emu_config_sync_hot. This keeps that true at the source level:
#
#   1. CPU, speedhack and gamefix settings, or EmuConfig as a whole, are
#      written only where an emu_config_sync_hot() call follows in the
#      same function, or inside the functions that resync for them
#      (vm_load_settings and the ApplyGameFixes it calls, and the two
#      Pcsx2Config.c functions in HotConfig.h), in the C units and the C++;
#   2. vm_load_settings calls emu_config_sync_hot after ApplyGameFixes.
#
# A write anywhere else leaves the hot paths on the old value: a game
# fix that never takes effect, or vtlb taking the recompiler's path with
# the interpreter running. The negative case checks a stray write is
# caught.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

ALLOWED='vm_load_settings|ApplyGameFixes|emu_config_sync_hot|emu_config_disable_fastmem'

# file:line:function for every write to a mirrored setting that no
# emu_config_sync_hot() call follows in the same function. A field name
# may hold digits (vu0Overflow); the pattern once stopped at them, and
# the writes to such fields were never seen.
writes() {
	awk '
	function flush() { if (pending != "") printf "%s", pending; pending = "" }
	FNR == 1 { flush(); fn = "" }
	/^[A-Za-z_].*[A-Za-z_0-9:]+[ \t]*\([^;]*$/ { cand = $0 }
	/^\{/ { fn = cand; sub(/\(.*/, "", fn); n = split(fn, w, /[ \t*&]+/); fn = w[n]; pending = "" }
	/^\}/ { flush(); fn = "" }
	/^[ \t]*(\/\/|\/\*|\*)/ { next }
	/EmuConfig(\.(Cpu|Speedhacks|Gamefixes)[A-Za-z_0-9.]*)?[ \t]*(=[^=]|\|=|&=)/ ||
	/GameDatabase_ApplyGameFixes\([^,]*,[ \t]*&?EmuConfig/ ||
	/EmuConfig\.Gamefixes\.(Set|DisableAll)\(/ {
		w1 = FILENAME ":" FNR ":" (fn == "" ? "<file scope>" : fn) "\n"
		if (fn == "") printf "%s", w1; else pending = pending w1
		next
	}
	/emu_config_sync_hot\(\)/ { pending = "" }
	END { flush() }' "$@"
}

echo "== writes to the mirrored settings, outside a resync =="
# Both languages: the units that write the settings most became C, and a
# scan of the C++ alone passed with none of them in it.
FILES=$(find "$ROOT/pcsx2" "$ROOT/libretro" \( -name '*.cpp' -o -name '*.c' \) -not -path '*/libretro-common/*' -not -path '*/parallel-gs/*' | sort)
BAD=$(writes $FILES | grep -vE ":($ALLOWED)\$" || true)
if [ -n "$BAD" ]; then
	echo "$BAD" | sed "s|^$ROOT/||; s/^/  FAIL: /"
	echo "  each needs emu_config_sync_hot() after it, or to move into vm_load_settings"
	exit 1
fi
echo "  none"

echo "== vm_load_settings resyncs after the game fixes =="
awk '/^void vm_load_settings\(void\)/ { inb = 1 } inb && /ApplyGameFixes\(\)/ { af = NR }
	inb && /emu_config_sync_hot\(\)/ { sy = NR } inb && /^\}/ { exit }
	END { exit !(af && sy > af) }' "$ROOT/pcsx2/VMManager.c" ||
	{ echo "  FAIL: vm_load_settings must call emu_config_sync_hot() after ApplyGameFixes()"; exit 1; }
echo "  ok"

echo "== negative: stray writes are caught =="
# a write with no resync; one to a field with a digit in its name; one
# after the resync; and, not caught, one the resync follows
printf 'void SomethingElse()\n{\n\tEmuConfig.Speedhacks.WaitLoop = true;\n}\n' > "$DIR/.stray.c"
printf 'void Digits()\n{\n\tEmuConfig.Cpu.Recompiler.vu0Overflow = true;\n}\n' >> "$DIR/.stray.c"
printf 'void Late()\n{\n\temu_config_sync_hot();\n\tEmuConfig.Cpu.Recompiler.fpuOverflow = true;\n}\n' >> "$DIR/.stray.c"
printf 'void Resynced()\n{\n\tEmuConfig.Cpu.Recompiler.fpuOverflow = true;\n\temu_config_sync_hot();\n}\n' >> "$DIR/.stray.c"
CAUGHT=$(writes "$DIR/.stray.c" | grep -vE ":($ALLOWED)\$" | sed 's/.*://' | tr '\n' ' ')
rm -f "$DIR/.stray.c"
if [ "$CAUGHT" = "SomethingElse Digits Late " ]; then
	echo "  caught"
else
	echo "  FAIL: expected SomethingElse Digits Late, the audit reported: $CAUGHT"
	exit 1
fi
echo "hotconfig: ok"
