#!/bin/sh
# The IOP recompiler holds its values in x86 registers of IOP types only.
#
# The register allocator is shared with the EE recompiler, and a held
# register's type says where it is written back when it has to be
# flushed (iCore-32.c _writebackX86Reg). JR and JALR held their target
# in an X86TYPE_PCWRITEBACK register, the EE's, so a delay slot that
# flushed everything wrote the IOP's target to cpuRegs.pcWriteback, and
# the jump, finding the register gone, took psxRegs.pcWriteback, which
# nothing had written (PCSX2/pcsx2 f0c84e9). They now use
# X86TYPE_PSX_PCWRITEBACK.
#
# Checked: the IOP recompiler's sources name no x86 register type but
# X86TYPE_TEMP, X86TYPE_PSX and X86TYPE_PSX_PCWRITEBACK, and the
# allocator writes the last two back to psxRegs. Runnable from any
# directory.
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$DIR/../.." && pwd)

echo "== IOP recompiler: IOP register types only =="
FAIL=0
for f in "$ROOT/pcsx2/x86/iR3000A.c" "$ROOT/pcsx2/x86/iR3000Atables.c" "$ROOT/pcsx2/x86/iR3000A.h"; do
	BAD=$(grep -nE 'X86TYPE_[A-Z_]+' "$f" | grep -vE 'X86TYPE_(TEMP|PSX|PSX_PCWRITEBACK)\b' |
		grep -E 'X86TYPE_(GPR|FPRC|VIREG|PCWRITEBACK)\b' || true)
	if [ -n "$BAD" ]; then
		echo "  FAIL: $(basename "$f") uses an EE register type:"
		echo "$BAD" | sed 's/^/    /'
		FAIL=1
	fi
done

# where the allocator writes each IOP type back
CORE="$ROOT/pcsx2/x86/ix86-32/iCore-32.c"
for t in PSX:psxRegs.GPR PSX_PCWRITEBACK:psxRegs.pcWriteback; do
	TYPE=${t%%:*}
	DEST=${t#*:}
	if ! awk -v t="case X86TYPE_$TYPE:" -v d="$DEST" '
		index($0, t) { on = 1; next }
		on && /case X86TYPE_|default:/ { exit }
		on && index($0, d) { found = 1 }
		END { exit !found }' "$CORE"; then
		echo "  FAIL: X86TYPE_$TYPE is not written back to $DEST"
		FAIL=1
	fi
done

if [ "$FAIL" -ne 0 ]; then
	exit 1
fi
echo "iopregtypes: ok"
