#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "IopIdle.h"

typedef struct Clock { u32 cycle; s32 budget; u32 deadline; } Clock;
typedef char ClockLayout[(sizeof(Clock)==12)?1:-1];
extern int iop_idle_reference(Clock* clock);
static unsigned checks,accepted;
static u32 seed=0x5a1927f3;
static u32 random32(void) { seed^=seed<<13;seed^=seed>>17;seed^=seed<<5;return seed; }
static void require(bool ok,const char* text)
{
	checks++;
	if(!ok) { fprintf(stderr,"iopidle: %s\n",text);exit(1); }
}
static void compare(u32 cycle,s32 budget,u32 deadline)
{
	Clock original,expected,actual;
	u32 delta=0xdeadbeef;
	bool used;
	original.cycle=cycle;original.budget=budget;original.deadline=deadline;
	expected=original;actual=original;
	used=iopIdleFinishDelta(cycle,deadline,budget,&delta);
	if(!used) {
		require(delta==0xdeadbeef,"declined shortcut mutated output");
		return;
	}
	accepted++;
	require(iop_idle_reference(&expected),"native block would poll an event instead of exiting");
	actual.cycle+=delta;actual.budget=budget-(s32)(delta<<3);
	require(!memcmp(&actual,&expected,sizeof(actual)),"shortcut differs from native WaitLoop arithmetic");
	require(actual.budget<=0,"shortcut crossed an event before budget ended");
	require(actual.cycle>=cycle && actual.cycle<=deadline,"shortcut crossed deadline/wraparound");
}
int main(void)
{
	IopIdleEntry entry;
	u32 i,j,k,pc,jump;
	const u32 cycles[]={0,1,123,0x7ffffff0u,0x80000000u,0xfffffff0u,0xffffffffu};
	const s32 budgets[]={(-2147483647-1),-8,-1,0,1,7,8,9,15,16,17,384,10000,2147483647};
	const u32 deadlines[]={0,1,124,384,0x7fffffffu,0xfffffff0u,0xffffffffu};
	for(i=0;i<sizeof(cycles)/sizeof(cycles[0]);i++)
	 for(j=0;j<sizeof(budgets)/sizeof(budgets[0]);j++)
	  for(k=0;k<sizeof(deadlines)/sizeof(deadlines[0]);k++) compare(cycles[i],budgets[j],deadlines[k]);
	for(i=0;i<1000000;i++) {
		u32 c=random32(),b=random32(),d=random32();
		compare(c,(s32)b,d);
	}
	for(i=1;i<=128;i++) {
		compare(100,(s32)i,100+((i+7)>>3));
		compare(100,(s32)i,99+((i+7)>>3));
	}
	require(accepted>100000,"no useful shortcut coverage");
	pc=0x12340;jump=0x08000000u|(pc>>2);
	require(iopIdleSelfJump(pc,jump,0),"pure J/NOP not recognized");
	require(!iopIdleSelfJump(pc,jump,0x24020001),"delay-slot side effect accepted");
	require(!iopIdleSelfJump(pc,jump+1,0),"different target accepted");
	require(!iopIdleSelfJump(pc,jump|0x04000000,0),"JAL accepted");
	require(!iopIdleSelfJump(0x0ffffffc,0x0bffffff,0),"jump-region boundary accepted");
	entry.guest_pc=pc;entry.compiled=(uptr)0x12345678;
	require(iopIdleMatches(&entry,pc,entry.compiled),"compiled identity rejected");
	require(!iopIdleMatches(&entry,pc,(uptr)0x87654321),"invalidation/recompilation retained shortcut");
	require(!iopIdleMatches(&entry,pc+4,entry.compiled),"different guest PC accepted");
	require(!iopIdleMatches(&entry,pc|0x80000000,entry.compiled),"raw-PC alias accepted");
	memset(&entry,0,sizeof(entry));
	require(!iopIdleMatches(&entry,0,0),"reset cache accepted an entry");
	printf("iopidle: %u checks, %u native-reference comparisons passed\n",checks,accepted);
	return 0;
}
