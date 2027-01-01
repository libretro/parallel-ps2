#include <string.h>

static u32 kick_packet[40];
static unsigned kick_count;

u32 gif_unit_get_packet_size(GIF_PATH path, u8* mem, u32 offset, u32 size, bool flush)
{
	(void)path; (void)mem; (void)offset; (void)size; (void)flush;
	return sizeof(kick_packet);
}

u32 gif_unit_transfer(GIF_TRANSFER_TYPE type, u8* mem, u32 size)
{
	if (type != GIF_TRANS_XGKICK || size != sizeof(kick_packet))
		abort();
	memcpy(kick_packet, mem, size);
	kick_count++;
	return size;
}

static int test_kick(void)
{
	static PCSX2_ALIGN(16) u8 data[0x4000];
	static PCSX2_ALIGN(16) u8 code[0x4000];
	/* XGKICK vi14, then SQ at 3, 5, 7 and in the branch delay slot. */
	static const u32 chain[] = {
		0x800076fc, 0x2ff, 0x03ee0803, 0x2ff, 0x03ee1005, 0x2ff,
		0x03ee1807, 0x2ff, 0x50000001, 0x2ff, 0x03ee2009, 0x2ff,
		0x8000033c, 0x400002ff, 0x8000033c, 0x2ff
	};
	/* Advance the kick VI, then SQ through another VI. */
	static const u32 indirect[] = {
		0x800076fc, 0x2ff, 0x120e7001, 0x2ff, 0x03e30802, 0x400002ff,
		0x8000033c, 0x2ff
	};
	/* XGKICK vi14, B, then SQ vf1,-4(vi3) in the delay slot. */
	static const u32 branch[] = {
		0x800076fc, 0x2ff, 0x40000002, 0x2ff, 0x03e30ffc, 0x2ff,
		0x8000033c, 0x2ff, 0x8000033c, 0x400002ff, 0x8000033c, 0x2ff
	};
	/* Advance vi3 before each SQ. JR executes the second store in its
	 * delay slot. Test both stores ahead, a tag alias, and a wrap into
	 * the already consumed packet prefix. */
	static const u32 stepped[] = {
		0x800076fc, 0x2ff, 0x10031803, 0x2ff, 0x03e30ffe, 0x2ff,
		0x10031803, 0x2ff, 0x48007800, 0x2ff, 0x03e317fe, 0x2ff,
		0x8000033c, 0x400002ff, 0x8000033c, 0x2ff
	};
	/* XGKICK vi14, then consecutive SQs through vi3. The second
	 * destination is either packet data or the wrapped tag. */
	static const u32 consecutive[] = {
		0x800076fc, 0x2ff, 0x03e30803, 0x2ff, 0x03e31004, 0x400002ff,
		0x8000033c, 0x2ff
	};
	static const u32 bases[] = {0, 1, 1022, 7, 4, 2, 1023, 1021, 0, 1020};
	int i, j, errors = 0;
	vuRegs[1].Mem = data;
	vuRegs[1].Micro = code;
	vucpu_rec_vu1.Reset();
	for (i = 0; i < (int)(sizeof(bases) / sizeof(bases[0])); i++)
	{
		memset(data, 0, sizeof(data));
		memset(code, 0, sizeof(code));
		if (i >= 8)
			memcpy(code, consecutive, sizeof(consecutive));
		else if (i >= 5)
			memcpy(code, stepped, sizeof(stepped));
		else if (i >= 3)
			memcpy(code, branch, sizeof(branch));
		else if (i)
			memcpy(code, indirect, sizeof(indirect));
		else
			memcpy(code, chain, sizeof(chain));
		vucpu_rec_vu1.Clear(0, 0x4000);
		vuRegs[1].start_pc = 0;
		vuRegs[1].VI[REG_TPC].UL = 0;
		vuRegs[1].VI[14].UL = 0;
		vuRegs[1].VI[3].UL = bases[i];
		vuRegs[1].VI[15].UL = 6;
		for (j = 1; j <= 4; j++)
			vuRegs[1].VF[j].i.x = j;
		kick_count = 0;
		vuRegs[0].VI[REG_VPU_STAT].UL |= 0x100;
		vucpu_rec_vu1.Execute(100000);
		errors += kick_count != 1 || kick_packet[0] != 0;
		if (i == 5)
			errors += kick_packet[12] != 1 || kick_packet[24] != 2;
		else if (i == 6)
			errors += data[0] != 1 || data[48] != 2 || kick_packet[12] != 0;
		else if (i == 7)
			errors += data[16] != 2 || kick_packet[4] != 0;
		else if (i == 8)
			errors += kick_packet[12] != 1 || kick_packet[16] != 2;
		else if (i == 9)
			errors += data[0] != 2 || data[0x3ff0] != 1;
		else if (i == 2 || i == 4)
			errors += data[0] != 1;
		else
			for (j = 1; j <= (i ? 1 : 4); j++)
				errors += kick_packet[4 * (2 * j + 1)] != (u32)j;
	}
	printf("XGKICK store scheduling: %d failures\n", errors);
	return errors;
}
