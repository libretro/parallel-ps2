/* Reuse the surrounding-machine stubs, not the legacy transcript tests. */
#define main legacy_iopcore_main
#define iopMemRead16_slow legacy_read16
#define iopMemRead32_slow legacy_read32
#define iopMemWrite32 legacy_write32
#include "../iopcore/main.cpp"
#undef main
#undef iopMemRead16_slow
#undef iopMemRead32_slow
#undef iopMemWrite32
/* Route the real interpreter and HLE through the same I_CTRL semantics.
 * Trace instruction-time register effects as well as final machine state. */
struct Access { u32 addr, value, cycle, guest_pc, code, v0, v1, write, width; };
static Access s_accesses[8];
static unsigned s_access_count;
static bool s_trace_access;
static void record_access(u32 addr, u32 value, bool write, u32 width=32)
{
	if (!s_trace_access) return;
	if(s_access_count>=8) { fprintf(stderr,"too many IOP accesses\n"); exit(1); }
	Access* a=&s_accesses[s_access_count++];
	a->addr=addr&0x1fffffff; a->value=value; a->cycle=psxRegs.cycle;
	a->guest_pc=psxRegs.pc; a->code=psxRegs.code;
	a->width=width; a->v0=psxRegs.GPR.n.v0; a->v1=psxRegs.GPR.n.v1; a->write=write;
}
static bool counter_address(u32 addr)
{
 addr &= 0x1fffffff;
 return addr==0x1f801100 || addr==0x1f801110 || addr==0x1f801120 ||
  addr==0x1f801480 || addr==0x1f801490 || addr==0x1f8014a0;
}
extern "C" u16 iopMemRead16_slow(u32 addr)
{
 if (counter_address(addr)) {
  u16 value=(u16)(psxRegs.cycle*0x10201u+addr);
  record_access(addr,value,false,16); return value;
 }
 return legacy_read16(addr);
}
extern "C" u32 iopMemRead32_slow(u32 addr)
{
 if (counter_address(addr)) {
  u32 value=psxRegs.cycle*0x10201u+addr;
  record_access(addr,value,false); return value;
 }
	if ((addr&0x1fffffff)==HW_ICTRL)
	{
		u32 value=psxHu32(HW_ICTRL);
		record_access(addr,value,false); psxHu32(HW_ICTRL)=0;
		return value;
	}
	return legacy_read32(addr);
}
extern "C" void iopMemWrite32(u32 addr, u32 value)
{
	record_access(addr,value,true);
	if ((addr&0x1fffffff)==HW_ICTRL)
	{
		psxHu32(HW_ICTRL)=value; iopTestIntc(); return;
	}
	u32 phys=addr&0x1fffffff;
	const uptr page=psxMemRLUT[phys>>16];
	if (page && phys<ps2_exposed_iop_ram && !(phys&3))
		memcpy((void*)(page+(phys&0xffff)),&value,4);
	else
		legacy_write32(addr,value);
	psxCpu->Clear(phys&~3u,1);
}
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
	s_access_count=0; s_trace_access=false;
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
static void setup_interrupt(bool resume, u32 state, u32 arg)
{
	setup(false,64,0x8000,0);
	memcpy(s_mem+0x3200,suspend_interrupts,sizeof(suspend_interrupts));
	memcpy(s_mem+0x3300,resume_interrupts,sizeof(resume_interrupts));
	put(0x508,0x00020102); memcpy(s_mem+0x50c,"intrman",8);
	put(0x514,resume?0x08000cc0:0x08000c80); put(0x518,resume?0x24000012:0x24000011);
	psxRegs.GPR.n.a0=arg; psxRegs.CP0.n.Status=0x401;
	psxHu32(HW_ICTRL)=state; psxHu32(HW_IREG)=0xa55a; psxHu32(HW_IMASK)=0;
	memset(&cpuRegs,0,sizeof(cpuRegs)); cpuRegs.cycle=1000; cpuRegs.nextEventCycle=20000000;
	retro_atomic_store_release_int(&eeEventTestIsActive,1); iopEventAction=false;
	s_trace_access=true;
}
static void interrupt_differential(bool resume, u32 state, u32 arg)
{
	psxRegisters expected;
	cpuRegisters ee;
	u8 memory[MEMSIZE], hw[sizeof(iopHw)];
	Access accesses[8]; unsigned count;
	setup_interrupt(resume,state,arg); irxSetHLEEnabled(false); run();
	expected=psxRegs; ee=cpuRegs; memcpy(memory,s_mem,MEMSIZE); memcpy(hw,iopHw,sizeof(hw));
	count=s_access_count; memcpy(accesses,s_accesses,count*sizeof(Access));
	require(count==(resume||!arg?1u:2u),"unexpected LLE hardware access count");
	setup_interrupt(resume,state,arg); irxSetHLEEnabled(true); step();
	require(psxRegs.pc==0xc000,"interrupt call did not use HLE");
	require(!memcmp(&expected,&psxRegs,sizeof(expected)),"interrupt CPU state differs from LLE");
	require(!memcmp(&ee,&cpuRegs,sizeof(ee)),"interrupt EE scheduler differs from LLE");
	require(!memcmp(memory,s_mem,MEMSIZE) && !memcmp(hw,iopHw,sizeof(hw)),"interrupt RAM/hardware differs from LLE");
	require(count==s_access_count && !memcmp(accesses,s_accesses,count*sizeof(Access)),"interrupt access order/timing/registers differ");
	require(!iopEventAction,"no-pending-IRQ path scheduled an interrupt");
	setup_interrupt(resume,state,arg); irxSetHLEEnabled(true);
	psxRegs.pc=0x51c; psxRegs.code=resume?0x24000012:0x24000011;
	psxRegs.cycle+=2; psxRegs.iopCycleEE-=16;
	irxHLE handler=irxImportHLE(0x72746e69,0x006e616d,resume?18:17);
	require(handler && irxHLEIsTimed(handler) && handler()==2,"JIT interrupt hook rejected");
	expected.iopNextEventCycle=1000000;
	require(!memcmp(&expected,&psxRegs,sizeof(expected)),"JIT interrupt CPU state differs");
	require(!memcmp(memory,s_mem,MEMSIZE) && !memcmp(hw,iopHw,sizeof(hw)),"JIT interrupt RAM/hardware differs");
	require(count==s_access_count && !memcmp(accesses,s_accesses,count*sizeof(Access)),"JIT interrupt access sequence differs");
	require(!memcmp(&ee,&cpuRegs,sizeof(ee)) && !iopEventAction,"JIT no-pending-IRQ path changed scheduler");
}
static void interrupt_rejected(bool resume, const char* message)
{
	psxRegisters before;
	cpuRegisters ee;
	u8 memory[MEMSIZE], hw[sizeof(iopHw)];
	psxRegs.pc=0x51c; psxRegs.code=resume?0x24000012:0x24000011;
	before=psxRegs; ee=cpuRegs; memcpy(memory,s_mem,MEMSIZE); memcpy(hw,iopHw,sizeof(hw));
	irxHLE handler=irxImportHLE(0x72746e69,0x006e616d,resume?18:17);
	require(handler && handler()==0,message);
	require(!memcmp(&before,&psxRegs,sizeof(before)),"interrupt fallback changed CPU");
	require(!memcmp(&ee,&cpuRegs,sizeof(ee)),"interrupt fallback changed EE");
	require(!memcmp(memory,s_mem,MEMSIZE) && !memcmp(hw,iopHw,sizeof(hw)),"interrupt fallback changed RAM/hardware");
	require(!s_access_count && !iopEventAction,"interrupt fallback performed I/O or scheduled IRQ");
}
static void interrupt_tests(void)
{
	const u32 states[]={0,1,2,0xffffffff};
	const u32 outputs[]={0,0x8000,0x80008000,0x80000000};
	unsigned i,j,r;
	for(i=0;i<4;i++) for(j=0;j<4;j++) {
		interrupt_differential(false,states[i],outputs[j]);
		interrupt_differential(true,states[i],states[j]);
	}
	for(r=0;r<2;r++) {
		bool resume=r!=0;
		setup_interrupt(resume,1,resume?1:0x8000); irxSetHLEEnabled(false);
		require(!irxImportHLE(0x72746e69,0x006e616d,resume?18:17),"Off installed interrupt HLE");
		irxSetHLEEnabled(true);
		put(0x508,0x00020103); interrupt_rejected(resume,"unknown interrupt module version used HLE");
		setup_interrupt(resume,1,resume?1:0x8000); put(resume?0x3300:0x3200,0);
		interrupt_rejected(resume,"changed interrupt code used HLE");
		setup_interrupt(resume,1,resume?1:0x8000); psxRegs.iopNextEventCycle=124;
		interrupt_rejected(resume,"interrupt call crossed event");
		setup_interrupt(resume,1,resume?1:0x8000); psxRegs.iopCycleEE=1;
		interrupt_rejected(resume,"interrupt call crossed timeslice");
		setup_interrupt(resume,1,resume?1:0x8000); psxHu32(HW_IMASK)=0xffff;
		interrupt_rejected(resume,"pending interrupt used HLE");
		setup_interrupt(resume,0,resume?1:0x8000); psxHu32(HW_IMASK)=0xffff;
		interrupt_rejected(resume,"pending disabled interrupt used HLE");
		setup_interrupt(resume,1,resume?1:0x8000); psxRegs.CP0.n.Status|=0x10000;
		interrupt_rejected(resume,"cache isolation used interrupt HLE");
		setup_interrupt(resume,1,resume?1:0x8000); psxHu32(HW_ICFG)=8;
		interrupt_rejected(resume,"PS1 clock used interrupt HLE");
		setup_interrupt(resume,1,resume?1:0x8000); iopIsDelaySlot=1;
		interrupt_rejected(resume,"delay-slot interrupt used HLE");
	}
	irxSetHLEEnabled(true);
	for(i=0;i<6;i++) {
		if(i%3==2) setup_query(0x5600);
		else setup_interrupt(i%3==1,1,i%3==1?1:0x8000);
		step(); require(psxRegs.pc==0xc000,"shared INTRMAN cache mixed export implementations");
	}
	setup_interrupt(false,1,0x8000); step();
	setup_interrupt(false,1,0x8000); put(0x3200,0);
	interrupt_rejected(false,"cached suspend implementation accepted replaced code");
	setup_interrupt(true,1,1); step();
	setup_interrupt(true,1,1); put(0x508,0x00020103);
	interrupt_rejected(true,"cached resume implementation accepted unknown version");
	setup_interrupt(false,1,0x8000); put(0x900,0x08000c80); put(0x904,0x24000011);
	psxRegs.pc=0x900; step();
	require(psxRegs.pc==0xc000 && psxHu32(HW_ICTRL)==0 && iopMemRead32(0x8000)==1,
		"uncached long import span lost suspend target/output");
	const u32 bad_outputs[]={0x8001,0x1f801078,0x200000,0x3200,0x500,0x80000514};
	for(i=0;i<sizeof(bad_outputs)/sizeof(bad_outputs[0]);i++) {
		setup_interrupt(false,1,bad_outputs[i]); interrupt_rejected(false,"unsafe suspend output used HLE");
	}
}
static void setup_timer(u32 id, u32 start=100)
{
 setup_interrupt(false,1,0);
 memcpy(s_mem+0x3400,timer_counter,sizeof(timer_counter));
 put(0x508,0x00020101); memcpy(s_mem+0x50c,"timrman",8);
 put(0x514,0x08000d00); put(0x518,0x2400000a);
 psxRegs.GPR.n.a0=id; psxRegs.cycle=start; psxRegs.iopNextEventCycle=start+999900;
}
static void timer_differential(u32 id, u32 start=100)
{
 psxRegisters expected;
 cpuRegisters ee;
 u8 memory[MEMSIZE], hw[sizeof(iopHw)];
 Access accesses[8]; unsigned count;
 setup_timer(id,start); irxSetHLEEnabled(false); run();
 expected=psxRegs; ee=cpuRegs; memcpy(memory,s_mem,MEMSIZE); memcpy(hw,iopHw,sizeof(hw));
 count=s_access_count; memcpy(accesses,s_accesses,sizeof(accesses));
 require(count==1,"timer LLE did not issue exactly one counter read");
 setup_timer(id,start); irxSetHLEEnabled(true); step();
 require(psxRegs.pc==0xc000,"timer call did not use HLE");
 require(!memcmp(&expected,&psxRegs,sizeof(expected)),"timer CPU differs from LLE");
 require(!memcmp(&ee,&cpuRegs,sizeof(ee)),"timer EE scheduler differs from LLE");
 require(!memcmp(memory,s_mem,MEMSIZE) && !memcmp(hw,iopHw,sizeof(hw)),"timer RAM/hardware differs from LLE");
 require(count==s_access_count && !memcmp(accesses,s_accesses,count*sizeof(Access)),"timer access width/timestamp/registers differ");
 setup_timer(id,start); irxSetHLEEnabled(true);
 psxRegs.pc=0x51c; psxRegs.code=0x2400000a; psxCpu=&psxRec;
 psxRegs.cycle+=2; psxRegs.iopCycleEE-=16;
 irxHLE handler=irxImportHLE(0x726d6974,0x006e616d,10);
 require(handler && irxHLEIsTimed(handler) && handler()==2,"JIT timer hook rejected");
 /* Native x86's first branch block charges six cycles before MMIO;
  * the interpreter's load is timestamped one cycle later. */
 accesses[0].cycle--;
 accesses[0].value=accesses[0].cycle*0x10201u+accesses[0].addr;
 if(accesses[0].width==16) accesses[0].value=(u16)accesses[0].value;
 expected.GPR.n.v0=accesses[0].value;
 expected.iopNextEventCycle=start+999900;
 if (memcmp(&expected,&psxRegs,sizeof(expected))) {
  const u32* e=(const u32*)&expected; const u32* a=(const u32*)&psxRegs;
  for(unsigned k=0;k<sizeof(expected)/4;k++) if(e[k]!=a[k])
   fprintf(stderr,"timer id=%x word=%u expected=%x actual=%x\n",id,k,e[k],a[k]);
 }
 require(!memcmp(&expected,&psxRegs,sizeof(expected)),"JIT timer CPU differs");
 require(!memcmp(&ee,&cpuRegs,sizeof(ee)),"JIT timer scheduler differs");
 require(count==s_access_count && !memcmp(accesses,s_accesses,count*sizeof(Access)),"JIT timer access differs");
 require(!memcmp(memory,s_mem,MEMSIZE) && !memcmp(hw,iopHw,sizeof(hw)),"JIT timer RAM/hardware differs");
}
static void timer_rejected(const char* label)
{
 psxRegisters before;
 cpuRegisters ee;
 u8 memory[MEMSIZE], hw[sizeof(iopHw)];
 psxRegs.pc=0x51c; psxRegs.code=0x2400000a;
 before=psxRegs; ee=cpuRegs; memcpy(memory,s_mem,MEMSIZE); memcpy(hw,iopHw,sizeof(hw));
 irxHLE handler=irxImportHLE(0x726d6974,0x006e616d,10);
 require(handler && handler()==0,label);
 require(!memcmp(&before,&psxRegs,sizeof(before)),"timer fallback changed CPU");
 require(!memcmp(&ee,&cpuRegs,sizeof(ee)),"timer fallback changed EE");
 require(!memcmp(memory,s_mem,MEMSIZE) && !memcmp(hw,iopHw,sizeof(hw)),"timer fallback changed RAM/hardware");
 require(!s_access_count && !iopEventAction,"timer fallback performed I/O or scheduled IRQ");
}
static void timer_handoff_rejected(void)
{
 setup_timer(0xbf801100u>>2); irxSetHLEEnabled(true);
 psxCpu=&psxRec; psxRegs.pc=0x518; psxRegs.code=0x08000d00;
 psxRegisters before=psxRegs;
 cpuRegisters ee=cpuRegs;
 u8 memory[MEMSIZE], hw[sizeof(iopHw)];
 memcpy(memory,s_mem,MEMSIZE); memcpy(hw,iopHw,sizeof(hw));
 irxHLE handler=irxImportHLE(0x726d6974,0x006e616d,10);
 require(handler && handler()==0,"mixed native/interpreter timer handoff used HLE");
 require(!memcmp(&before,&psxRegs,sizeof(before)),"timer handoff fallback changed CPU");
 require(!memcmp(&ee,&cpuRegs,sizeof(ee)),"timer handoff fallback changed scheduler");
 require(!memcmp(memory,s_mem,MEMSIZE) && !memcmp(hw,iopHw,sizeof(hw)),"timer handoff fallback changed RAM/hardware");
 require(!s_access_count && !iopEventAction,"timer handoff fallback performed I/O");
}
static void timer_tests(void)
{
 timer_handoff_rejected();
 const u32 addresses[]={0xbf801100,0xbf801110,0xbf801120,0xbf801480,0xbf801490,0xbf8014a0};
 unsigned i,j;
 for(i=0;i<6;i++) for(j=0;j<4;j++) timer_differential((addresses[i]>>2)|(j<<30));
 for(i=0;i<6;i++) { timer_differential(addresses[i]>>2,0); timer_differential(addresses[i]>>2,0xfffffffc); }
 setup_timer(addresses[0]>>2); irxSetHLEEnabled(false);
 require(!irxImportHLE(0x726d6974,0x006e616d,10),"Off installed timer HLE");
 irxSetHLEEnabled(true);
 for(i=0;i<12;i++) {
  setup_timer(addresses[0]>>2); put(0x3400+i*4,timer_counter[i]^1);
  timer_rejected("changed timer implementation used HLE");
 }
 setup_timer(addresses[0]>>2); put(0x508,0x00020102); timer_rejected("unknown timer version used HLE");
 setup_timer(addresses[0]>>2); put(0x50c,0); timer_rejected("wrong timer module used HLE");
 setup_timer(addresses[0]>>2); put(0x518,0x24000008); timer_rejected("wrong timer ordinal used HLE");
 setup_timer(addresses[0]>>2); psxRegs.iopNextEventCycle=109; timer_rejected("timer crossed event");
 setup_timer(addresses[0]>>2); psxRegs.iopCycleEE=72; timer_rejected("timer crossed EE budget");
 setup_timer(addresses[0]>>2); psxHu32(HW_IMASK)=0xffff; timer_rejected("timer ignored pending IRQ");
 setup_timer(addresses[0]>>2); psxRegs.CP0.n.Status|=0x10000; timer_rejected("cache isolation used timer HLE");
 setup_timer(addresses[0]>>2); psxHu32(HW_ICFG)=8; timer_rejected("PS1 mode used timer HLE");
 setup_timer(addresses[0]>>2); iopIsDelaySlot=1; timer_rejected("delay-slot timer used HLE");
 const u32 bad_ids[]={0,0xffffffff,0x8000>>2,0xbf801104>>2,0x9f801100>>2,0xbf8014b0>>2};
 for(i=0;i<sizeof(bad_ids)/sizeof(bad_ids[0]);i++) {
  setup_timer(bad_ids[i]); timer_rejected("non-counter timer ID used HLE");
 }
 setup_timer(addresses[0]>>2); irxSetHLEEnabled(true); step();
 setup_timer(addresses[0]>>2); put(0x3400,0); timer_rejected("cached timer code accepted replacement");
 setup_timer(addresses[0]>>2); step(); require(psxRegs.pc==0xc000,"restored timer code rejected");
 setup_timer(addresses[0]>>2); put(0x508,0x00020102); timer_rejected("cached timer identity accepted new version");
 setup_timer(addresses[0]>>2); put(0x900,0x08000d00); put(0x904,0x2400000a);
 psxRegs.pc=0x900; step(); require(psxRegs.pc==0xc000,"long timer import span rejected");
 for(i=0;i<6;i++) {
  if(i%3==0) setup_timer(addresses[0]>>2);
  else if(i%3==1) setup_query(0x5600);
  else setup_interrupt(true,1,1);
  step(); require(psxRegs.pc==0xc000,"shared module verification cache mixed adapters");
 }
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
	interrupt_tests();
	timer_tests();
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
	setup_interrupt(false,1,0x700000); memcpy(toolram,s_mem,MEMSIZE);
	ps2_exposed_iop_ram=8u*1024u*1024u;
	psxRegs.pc=0x514; step();
	require(psxRegs.pc==0xc000 && psxHu32(HW_ICTRL)==0 &&
		iopMemRead32(0x700000)==1,"suspend state output failed in upper TOOL RAM");
	ps2_exposed_iop_ram=2u*1024u*1024u; psxHu32(HW_ICTRL)=1;
	psxRegs.GPR.n.a0=0x700000; psxRegs.pc=0x51c; psxRegs.code=0x24000011;
	irxHLE suspend=irxImportHLE(0x72746e69,0x006e616d,17);
	require(suspend && suspend()==0 && psxHu32(HW_ICTRL)==1,
		"retail upper suspend pointer performed a destructive read");
	fclose(s_out); printf("iophle: %u checks passed\n",checks); return 0;
}
