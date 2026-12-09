/* Pure self-jump loops have no state effects before their next event.
 * These helpers preserve the existing x86 WaitLoop fast-forward contract. */
#ifndef PCSX2_IOP_IDLE_H
#define PCSX2_IOP_IDLE_H
#include "common/Pcsx2Types.h"
#include "common/Pcsx2Defs.h"

typedef struct IopIdleEntry
{
	u32 guest_pc;
	uptr compiled;
} IopIdleEntry;

static __fi bool iopIdleSelfJump(u32 guest_pc, u32 jump, u32 delay)
{
	return (jump >> 26) == 2 && delay == 0 &&
		(((guest_pc + 4) & 0xf0000000u) | ((jump & 0x03ffffffu) << 2)) == guest_pc;
}

static __fi bool iopIdleMatches(const IopIdleEntry* entry, u32 guest_pc,
	uptr compiled)
{
	return entry->compiled && entry->guest_pc == guest_pc && entry->compiled == compiled;
}

static __fi bool iopIdleFinishDelta(u32 cycle, u32 deadline, s32 budget, u32* delta)
{
	u32 count, next;
	if (budget <= 0 || (u32)budget > 0x7ffffff8u)
		return false;
	count = ((u32)budget + 7u) >> 3;
	next = cycle + count;
	/* Leave wraparound, half-range timestamps, oversized signed budgets
	 * and events inside the timeslice to the native path. Its CMOVNS uses
	 * the sign bit, and its budget exit uses SUB's signed flags.
	 * Equality exits on budget before polling,
	 * exactly like iPsxBranchTest's WaitLoop branch. */
	if (next < cycle || (u32)(deadline - cycle) > 0x7fffffffu || next > deadline)
		return false;
	*delta = count;
	return true;
}
#endif
