/* What microVU.c reaches outside a VU1 micro program: the COP2 macro
 * mode's EE recompiler hooks, the GIF, MTVU and the event queue. A VU1
 * program run on its own reaches none of them, so each aborts. Built
 * apart from the headers: only the names matter to the linker. */
#include <stdio.h>
#include <stdlib.h>

static void reached(const char* who)
{
	fprintf(stderr, "mvuexec: %s was called; a VU1 program should not reach it\n", who);
	abort();
}

#define STUB(n) void n(void); void n(void) { reached(#n); }
STUB(CPU_INT)
STUB(SaveState_FreezeMem)
STUB(TrySwapDelaySlot)
STUB(VCALLMS)
STUB(VCALLMSR)
STUB(_allocX86reg)
STUB(_checkX86reg)
STUB(_deleteEEreg128)
STUB(_eeFlushAllDirty)
STUB(_eeMoveGPRtoM)
STUB(_eeMoveGPRtoR32)
STUB(_freeX86reg)
STUB(_freeX86regWithoutWriteback)
STUB(_vu0FinishMicro)
STUB(_vu0WaitMicro)
STUB(gif_path_copy)
STUB(gif_unit_get_packet_size)
STUB(gif_unit_transfer)
STUB(hwIntcIrq)
STUB(iFlushCall)



STUB(recCall)
STUB(recDoBranchImm)
STUB(scaleblockcycles_clear)
STUB(vtlb_DynGenReadQuad)
STUB(vtlb_DynGenReadQuad_Const)
STUB(vtlb_DynGenWrite)
STUB(vtlb_DynGenWrite_Const)
STUB(vu0ResetRegs)
STUB(vu1ExecMicro)
STUB(vu1Finish)
STUB(vu1ResetRegs)
STUB(vucpu_execute_block_jit)

int mtvu_is_open(void);
int mtvu_is_open(void) { return 0; }
void mtvu_open(void);
void mtvu_open(void) { }
void mtvu_wait_vu(void);
void mtvu_wait_vu(void) { }
void mtvu_get_changes(void);
void mtvu_get_changes(void) { }
