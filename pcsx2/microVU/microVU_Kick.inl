/* A second indirect SQ can finish the same packet. Track constant changes
 * to its base VI so the last store can tell whether the first already
 * sent the packet. Restrict this to straight-line address updates and
 * a non-linking branch with its delay slot inside the block. */
static void mVUextendKickGuard(microVU* mVU, u32 first, u32 end)
{
	const u32* words = (const u32*)vuRegs[1].Micro;
	const u32 sq = words[first * 2];
	const u32 base = (sq >> 16) & 15;
	u32 delta = 0;
	u32 i;
	for (i = first + 1; i < end; i++)
	{
		microOp* op = &mVU->prog.IRinfo.info[i];
		const u32 lower = words[2 * i];
		const u32 opcode = lower >> 25;
		if (op->stall || op->uOp.iBit || op->uOp.dBit || op->uOp.tBit ||
		    op->isBadOp)
			return;
		if (opcode == 0x20 || opcode == 0x24 || opcode == 0x28 || opcode == 0x29)
			continue;
		if (((lower >> 16) & 15) != base)
			return;
		if ((opcode == 8 || opcode == 9) && ((lower >> 11) & 15) == base && base)
		{
			/* The high immediate bits vanish when wrapping VU1 memory. */
			delta += opcode == 8 ? (lower & 1023) : -(lower & 1023);
			continue;
		}
		if (opcode == 1 && op->lOp.isMemWrite)
		{
			mVU->prog.IRinfo.info[first].kickContinues = 1;
			op->kickDelta = (delta + lower - sq) & 1023;
			/* At two cycles per quadword, preserve a partially read
			 * quadword as well as the fully consumed prefix. */
			op->guardKick = (i - first + 3) / 2;
		}
		return;
	}
}

/* XGKICK reads a quadword every two cycles. If the producer keeps
 * filling its packet with SQs based on the kick VI, issue one snapshot
 * after the stores that precede the reader. Only look inside this block.
 * B/IBEQ/IBNE can separate the stores from the final delay-slot store. */
static void mVUfinishKickStores(microVU* mVU, u32 pair)
{
	const u32* words = (const u32*)vuRegs[1].Micro;
	const u32 base = (words[2 * pair] >> 11) & 15;
	const u32 end = mVUstartPC / 2 + mVUcount;
	microOp* pending = NULL;
	u32 cycles = 0;
	u32 i;
	int base_changed = 0;
	for (i = pair + 1; i < end; i++)
	{
		microOp* op = &mVU->prog.IRinfo.info[i];
		const u32 lower = words[2 * i];
		const u32 opcode = lower >> 25;
		const u32 offset = lower & 0x3ff; /* VU1 wraps at 1024 quadwords. */
		if (op->uOp.iBit || op->uOp.dBit || op->uOp.tBit || op->isBadOp)
			break;
		if (i == pair + 1)
		{
			if (!op->doXGKICK)
				break;
			pending = op;
		}
		cycles += 1 + op->stall;
		/* The first SQ already runs before the normal snapshot and
		 * leaves all address registers intact. Its base does not
		 * constrain the next store, which gets its own alias check. */
		if (cycles == 1 && opcode == 1 && op->lOp.isMemWrite)
			continue;
		/* At cycle two only the tag has been read. If the second SQ
		 * uses another VI, check its wrapped destination at runtime. */
		if (i == pair + 2 && cycles == 2 && opcode == 1 && op->lOp.isMemWrite &&
		    (base_changed || ((lower >> 16) & 15) != base))
		{
			pending->doXGKICK = 0;
			op->guardKick = 1;
			mVUextendKickGuard(mVU, i, end);
			break;
		}
		if ((opcode == 8 || opcode == 9) && cycles == 1) /* IADDIU / ISUBIU */
		{
			base_changed = ((lower >> 16) & 15) == base;
			continue;
		}
		if (base_changed)
			break;
		if (opcode == 0x20 || opcode == 0x28 || opcode == 0x29) /* B / IBEQ / IBNE */
			continue;
		if (opcode != 1 || ((lower >> 16) & 15) != base ||
		    2 * offset <= cycles || !op->lOp.isMemWrite)
			break;
		if (op != pending)
		{
			pending->doXGKICK = 0;
			op->doXGKICK = 1;
			op->XGKICKPC = i * 8;
			pending = op;
		}
	}
}

static void mVUscheduleKickStores(microVU* mVU)
{
	const u32 start = mVUstartPC / 2;
	u32 i;
	if (EmuConfig.Gamefixes.IbitHack || start + mVUcount > mVU->microMemSize / 8)
		return;
	for (i = start; i < start + mVUcount; i++)
		if (mVU->prog.IRinfo.info[i].lOp.isKick)
			mVUfinishKickStores(mVU, i);
}
