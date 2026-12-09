/* Reuse the surrounding-machine stubs, not the legacy transcript tests. */
#define main legacy_iopcore_main
#include "../iopcore/main.cpp"
#undef main
#include "fixtures.h"
#define HAVE_NO_LANGEXTRA
#include "../../libretro/libretro_core_options.h"
static u8 toolram[8u * 1024u * 1024u];

static unsigned checks;
static void require(bool ok, const char* message)
{
	checks++;
	if (!ok) { fprintf(stderr, "iophle: %s\n", message); exit(1); }
}
static void put(u32 addr, u32 word) { memcpy(s_mem + addr, &word, 4); }
static void setup(bool copy, u32 length, u32 dest, u32 source)
{
	unsigned i;
	memset(&psxRegs, 0, sizeof(psxRegs));
	memset(iopHw, 0, sizeof(iopHw));
	for (i = 0; i < MEMSIZE; i++) s_mem[i] = (u8)(i * 13 + (i >> 5));
	memcpy(s_mem + 0x1000, copy_wrapper, sizeof(copy_wrapper));
	memcpy(s_mem + 0x2000, copy_helper, sizeof(copy_helper));
	memcpy(s_mem + 0x1200, fill_wrapper, sizeof(fill_wrapper));
	memcpy(s_mem + 0x2200, fill_helper, sizeof(fill_helper));
	put(0x1024, 0x0c000800); put(0x102c, 0x08000416);
	put(0x1224, 0x0c000880); put(0x122c, 0x08000494);
	put(0x500, 0x41e00000); put(0x504, 0); put(0x508, 0x00020101);
	memcpy(s_mem + 0x50c, "sysclib", 8);
	put(0x514, copy ? 0x08000400 : 0x08000480);
	put(0x518, 0x24000000 | (copy ? 12 : 14));
	for (i = 1; i < 34; i++) psxRegs.GPR.r[i] = i * 0x1234567u;
	psxRegs.GPR.n.a0 = dest; psxRegs.GPR.n.a1 = source;
	psxRegs.GPR.n.a2 = length; psxRegs.GPR.n.sp = 0xb800;
	psxRegs.GPR.n.ra = 0xc000; psxRegs.pc = 0x514;
	psxRegs.cycle = 123; psxRegs.iopCycleEE = 1000000;
	psxRegs.iopNextEventCycle = 1000000;
	psxNextStartCounter = 0; psxNextDeltaCounter = 2000000;
	iopIsDelaySlot = 0; psxCpu = &psxInt;
}
static void step(void)
{
	psxRegs.code = iopMemRead32(psxRegs.pc); psxRegs.pc += 4;
	psxRegs.cycle++; psxRegs.iopCycleEE -= 8;
	psxBSC[psxRegs.code >> 26]();
}
static void run(void)
{
	unsigned limit = 100000;
	while (psxRegs.pc != 0xc000 && limit--) step();
	require(psxRegs.pc == 0xc000, "LLE fixture did not return");
}
static void differential(bool copy, u32 count, u32 dest, u32 source)
{
	psxRegisters expected;
	u8 memory[MEMSIZE];
	setup(copy, count, dest, source); irxSetHLEEnabled(false); run();
	expected = psxRegs; memcpy(memory, s_mem, MEMSIZE);
	setup(copy, count, dest, source); irxSetHLEEnabled(true);
	step();
	require(psxRegs.pc == 0xc000, "supported call did not use HLE");
	if (memcmp(&expected.GPR, &psxRegs.GPR, sizeof(expected.GPR)) ||
		expected.cycle != psxRegs.cycle) {
		fprintf(stderr,"copy=%d n=%u dst=%x src=%x cycles LLE=%u HLE=%u\n",
			copy,count,dest,source,expected.cycle,psxRegs.cycle);
		for(unsigned i=0;i<34;i++) if(expected.GPR.r[i]!=psxRegs.GPR.r[i])
			fprintf(stderr,"reg%u LLE=%x HLE=%x\n",i,expected.GPR.r[i],psxRegs.GPR.r[i]);
	}
	require(!memcmp(&expected, &psxRegs, sizeof(expected)), "CPU state differs from LLE");
	require(!memcmp(memory, s_mem, MEMSIZE), "RAM differs from LLE");
	/* x86 calls after charging both stub instructions. No event is due,
	 * so the JIT keeps its existing deadline rather than polling at JR. */
	setup(copy, count, dest, source); irxSetHLEEnabled(true);
	psxRegs.pc = 0x51c; psxRegs.code = 0x24000000 | (copy ? 12 : 14);
	psxRegs.cycle += 2; psxRegs.iopCycleEE -= 16;
	irxHLE handler = irxImportHLE(0x63737973,0x0062696c,copy?12:14);
	require(handler && irxHLEIsTimed(handler) && handler() == 2, "JIT hook rejected supported call");
	expected.iopNextEventCycle = 1000000;
	require(!memcmp(&expected, &psxRegs, sizeof(expected)), "JIT hook CPU state differs");
	require(!memcmp(memory, s_mem, MEMSIZE), "JIT hook RAM differs");
}
static void rejected(const char* label)
{
	psxRegisters before;
	u8 memory[MEMSIZE];
	psxRegs.pc = 0x51c; psxRegs.code = 0x2400000c;
	before = psxRegs; memcpy(memory,s_mem,MEMSIZE);
	irxHLE handler = irxImportHLE(0x63737973,0x0062696c,12);
	require(handler && handler() == 0,label);
	require(!memcmp(&before,&psxRegs,sizeof(before)), "fallback modified CPU state");
	require(!memcmp(memory,s_mem,MEMSIZE), "fallback modified RAM");
}
static void setup_query(u32 stack)
{
	setup(false,64,0x8000,0);
	memcpy(s_mem+0x3000,query_context,sizeof(query_context));
	put(0x508,0x00020102); memcpy(s_mem+0x50c,"intrman",8);
	put(0x514,0x08000c00); put(0x518,0x24000017);
	psxRegs.GPR.n.sp=stack;
}
static void query_differential(u32 stack)
{
	psxRegisters expected;
	u8 memory[MEMSIZE];
	setup_query(stack); irxSetHLEEnabled(false); run();
	expected=psxRegs; memcpy(memory,s_mem,MEMSIZE);
	setup_query(stack); irxSetHLEEnabled(true); step();
	require(psxRegs.pc==0xc000,"context query did not use HLE");
	require(!memcmp(&expected,&psxRegs,sizeof(expected)),"context query CPU differs from LLE");
	require(!memcmp(memory,s_mem,MEMSIZE),"context query changed RAM");
	setup_query(stack); irxSetHLEEnabled(true);
	psxRegs.pc=0x51c; psxRegs.code=0x24000017;
	psxRegs.cycle+=2; psxRegs.iopCycleEE-=16;
	irxHLE handler=irxImportHLE(0x72746e69,0x006e616d,23);
	require(handler && irxHLEIsTimed(handler) && handler()==2,"JIT context query rejected");
	expected.iopNextEventCycle=1000000;
	require(!memcmp(&expected,&psxRegs,sizeof(expected)),"JIT context query CPU differs");
	require(!memcmp(memory,s_mem,MEMSIZE),"JIT context query changed RAM");
}
static void query_rejected(const char* label)
{
	psxRegisters before;
	u8 memory[MEMSIZE];
	psxRegs.pc=0x51c; psxRegs.code=0x24000017;
	before=psxRegs; memcpy(memory,s_mem,MEMSIZE);
	irxHLE handler=irxImportHLE(0x72746e69,0x006e616d,23);
	require(handler && handler()==0,label);
	require(!memcmp(&before,&psxRegs,sizeof(before)),"context fallback changed CPU");
	require(!memcmp(memory,s_mem,MEMSIZE),"context fallback changed RAM");
}
int main(void)
{
	unsigned i, n, offset;
	emu_config_init(&EmuConfig); s_out = tmpfile();
	for(i=0;i<0x10000;i++) s_rlut[i] = 0;
	s_rlut[0]=(uptr)s_mem; psxRec=s_rec;
	for(n=16;n<=256;n++) for(offset=0;offset<4;offset++) {
		differential(true,n,0x8000+offset,0x6000);
		differential(false,n,0x8000+offset,0);
		differential(false,n,0x8000+offset,0x12345678);
	}
	for (i=0; option_defs_us[i].key; i++)
		if (!strcmp(option_defs_us[i].key,"pcsx2_hle_emulation")) break;
	require(option_defs_us[i].key && !strcmp(option_defs_us[i].category_key,"system") &&
		!strcmp(option_defs_us[i].default_value,"disabled"),"HLE option must default Off under System");
	for (i=0x5200;i<=0x5c00;i++) query_differential(i);
	query_differential(0); query_differential(0xffffffff);
	query_differential(0x80005331); query_differential(0xa0005b30);
	setup_query(0x5600); irxSetHLEEnabled(false);
	require(!irxImportHLE(0x72746e69,0x006e616d,23),"Off installed context HLE");
	irxSetHLEEnabled(true);
	put(0x508,0x00020101); query_rejected("unknown intrman version used HLE");
	setup_query(0x5600); put(0x3000,0); query_rejected("changed intrman code used HLE");
	setup_query(0x5600); psxRegs.iopNextEventCycle=124; query_rejected("context query crossed event");
	setup_query(0x5600); psxRegs.iopCycleEE=1; query_rejected("context query crossed timeslice");
	setup_query(0x5600); psxHu32(HW_ICFG)=8; query_rejected("PS1 context query used HLE");
	setup_query(0x5600); iopIsDelaySlot=1; query_rejected("delay-slot context query used HLE");
	setup_query(0x5600); psxHu32(0x1078)=1; psxHu32(0x1070)=1; psxHu32(0x1074)=1;
	query_rejected("context query ignored asserted IRQ");
	setup_query(0x5600); irxSetHLEEnabled(true); step();
	setup_query(0x5600); put(0x3000,0); step();
	require(psxRegs.pc==0x3000,"context code cache accepted changed code");
	setup_query(0x5600); step(); require(psxRegs.pc==0xc000,"context code cache failed after restoration");
	setup_query(0x5600); irxSetHLEEnabled(true); step();
	setup_query(0x5600); put(0x508,0x00020101); step();
	require(psxRegs.pc==0x3000,"context identity cache accepted new ABI version");
	setup_query(0x5600); irxSetHLEEnabled(true);
	put(0x554,0x08000c00); put(0x558,0x24000017); psxRegs.pc=0x554; step();
	require(psxRegs.pc==0xc000,"later context import failed");
	setup_query(0x5600);
	put(0x554,0x08000c00); put(0x558,0x24000017); psxRegs.pc=0x554;
	put(0x540,0x41e00000); put(0x544,0); put(0x548,0x00020103);
	memcpy(s_mem+0x54c,"intrman",8); step();
	require(psxRegs.pc==0x3000,"context cache accepted a nearer unknown-version header");
	for (i=0;i<=64;i++)
	{
		u32 table=0x1000+(i&63)*0x80;
		setup_query(0x5600);
		put(table,0x41e00000); put(table+4,0); put(table+8,0x00020102);
		memcpy(s_mem+table+12,"intrman",8);
		put(table+20,0x08000c00); put(table+24,0x24000017);
		psxRegs.pc=table+20; step();
		require(psxRegs.pc==0xc000,"context cache eviction changed support");
	}
	/* Longer import spans use uncached verification, retaining support. */
	setup_query(0x5600); put(0x900,0x08000c00); put(0x904,0x24000017);
	psxRegs.pc=0x900; step(); require(psxRegs.pc==0xc000,"long context import span failed");
	setup_query(0x5600); put(0x900,0x08000c00); put(0x904,0x24000017);
	put(0x508,0x00020103); psxRegs.pc=0x900; step();
	require(psxRegs.pc==0x3000,"long context import span accepted unknown version");
	/* Cached/uncached RAM aliases must retain their register arithmetic. */
	differential(true,64,0x80008000,0xa0006000);
	setup(true,64,0x8000,0x6000); irxSetHLEEnabled(false);
	require(!irxImportHLE(0x63737973,0x0062696c,12),"Off installed optional HLE");
	irxSetHLEEnabled(true);
	require(!irxImportHLE(0x63737973,0x0062696c,15),"unsupported export installed HLE");
	require(!irxImportHLE(0x6d646170,0x006e61,12),"unsupported module installed HLE");
	put(0x508,0x00020102); rejected("unknown version used HLE");
	setup(true,64,0x8000,0x6000); put(0x1010,0); rejected("changed wrapper used HLE");
	setup(true,64,0x8000,0x6000); put(0x2010,0); rejected("changed helper used HLE");
	setup(true,64,0x8000,0x6000); put(0x102c,0x08000417); rejected("changed return jump used HLE");
	setup(true,64,0x8000,0x6000); psxRegs.iopNextEventCycle=124; rejected("near event used HLE");
	setup(true,64,0x8000,0x6000); psxRegs.iopCycleEE=1; rejected("short timeslice used HLE");
	setup(true,64,0x8000,0x6000); psxRegs.CP0.n.Status=0x10000; rejected("cache isolation used HLE");
	setup(true,64,0x8000,0x6000); psxHu32(HW_ICFG)=8; rejected("PS1 mode used HLE");
	setup(true,64,0x8000,0x6000); psxHu32(0x1078)=1; psxHu32(0x1070)=1; psxHu32(0x1074)=1; rejected("asserted IRQ used HLE");
	setup(true,64,0x6010,0x6000); rejected("overlap used HLE");
	setup(true,64,0xb7e0,0x6000); rejected("stack alias used HLE");
	setup(true,64,0x1000,0x6000); rejected("self modifying wrapper used HLE");
	setup(true,64,0x2000,0x6000); rejected("self modifying helper used HLE");
	setup(true,64,0x500,0x6000); rejected("self modifying import used HLE");
	setup(true,64,0x1ffff0,0x6000); rejected("RAM boundary used HLE");
	setup(true,64,0x1f801000,0x6000); rejected("hardware used HLE");
	setup(true,64,0x8000,0x6000); psxRegs.GPR.n.sp=0xb801; rejected("unaligned stack used HLE");
	setup(true,0,0x8000,0x6000); rejected("zero size used HLE");
	setup(true,0xffffffff,0x8000,0x6000); rejected("negative size used HLE");
	/* A cached import must notice a different module version on the next
	 * call, just as a state load or a module replacement can introduce. */
	setup(true,64,0x8000,0x6000); irxSetHLEEnabled(true); step();
	setup(true,64,0x8000,0x6000); put(0x508,0x00020102); step();
	require(psxRegs.pc==0x1000,"cached import ignored changed version"); run();
	/* A new import header can replace the module identity without changing
	 * the stub itself. The older generic stub cache is not authoritative. */
	setup(true,64,0x8000,0x6000); irxSetHLEEnabled(true);
	put(0x554,0x08000400); put(0x558,0x2400000c); psxRegs.pc=0x554; step();
	require(psxRegs.pc==0xc000,"later import stub failed");
	setup(true,64,0x8000,0x6000);
	put(0x554,0x08000400); put(0x558,0x2400000c); psxRegs.pc=0x554;
	put(0x540,0x41e00000); put(0x544,0); put(0x548,0x00020102);
	memcpy(s_mem+0x54c,"sysclib",8); step();
	require(psxRegs.pc==0x1000,"replaced import header retained old version");
	/* Code-cache hits still validate bytes, and reject a replaced helper. */
	setup(true,64,0x8000,0x6000); irxSetHLEEnabled(true); step();
	setup(true,64,0x8000,0x6000); step();
	require(psxRegs.pc==0xc000,"verified code cache hit failed");
	setup(true,64,0x8000,0x6000); put(0x2010,0); step();
	require(psxRegs.pc==0x1000,"code cache accepted replaced helper");
	setup(true,64,0x8000,0x6000); step();
	require(psxRegs.pc==0xc000,"restored compatible code failed");
	/* TOOL RAM is not a dependency, and upper IOP RAM is usable when
	 * mapped. A retail-size limit must reject the identical upper range. */
	setup(true,64,0x700000,0x600000);
	memcpy(toolram,s_mem,MEMSIZE);
	for(i=0;i<128;i++) s_rlut[i]=(uptr)(toolram+(i<<16));
	for(i=0;i<64;i++) toolram[0x600000+i]=(u8)(i*7);
	ps2_exposed_iop_ram=8u*1024u*1024u;
	psxRegs.pc=0x51c; psxRegs.code=0x2400000c;
	irxHLE upper=irxImportHLE(0x63737973,0x0062696c,12);
	require(upper && upper()==2,"TOOL upper IOP RAM failed");
	require(!memcmp(toolram+0x700000,toolram+0x600000,64),"TOOL upper copy wrong");
	ps2_exposed_iop_ram=2u*1024u*1024u;
	psxRegs.GPR.n.a0=0x700000; psxRegs.GPR.n.a1=0x600000; psxRegs.GPR.n.a2=64;
	psxRegs.pc=0x51c; psxRegs.code=0x2400000c;
	require(upper()==0,"retail mode accepted TOOL address");
	fclose(s_out); printf("iophle: %u checks passed\n",checks); return 0;
}
