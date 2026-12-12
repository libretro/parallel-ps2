#include "Common.h"
#include "R5900.h"
#include "Memory.h"
#include "../../patch_manager/ttt/native_pose.h"
#include "../../patch_manager/ttt/pose/generated.h"
#include "../../patch_manager/ttt/pose/generated_usa1.h"
#include "../../patch_manager/ttt/pose/generated_pal.h"
#include "../../patch_manager/ttt/pose/generated_jp3.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
cpuRegisters cpuRegs;
fpuRegisters fpuRegs;
EEVM_MemoryAllocMess* eeMem;
u32 ps2_exposed_ram=PS2MEM_MAIN_RAM;
static unsigned exceptions,hookcalls,lastbd;
static uint32_t handled;
void cpuException(u32 code,u32 bd){assert(code==0x24);exceptions++;lastbd=bd;}
extern void intBREAK(void);
static uint32_t hook(uint32_t pc,uint32_t code,unsigned char* ram,size_t n)
{assert(pc==TTT_POSE_NATIVE_ENTRY+4 || pc==TTT_POSE_NATIVE_POST+4);assert(code==TTT_POSE_BREAK_ENTRY || code==TTT_USA1_POSE_BREAK_ENTRY || code==TTT_USA1_POSE_BREAK_POST || code==TTT_PAL_POSE_BREAK_ENTRY || code==TTT_PAL_POSE_BREAK_POST || code==TTT_JP3_POSE_BREAK_ENTRY || code==TTT_JP3_POSE_BREAK_POST);assert(ram==eeMem->Main && n==PS2MEM_MAIN_RAM);hookcalls++;return handled;}
int main(void)
{
 cpuRegisters before,expected;fpuRegisters fp;
 eeMem=(EEVM_MemoryAllocMess*)malloc(sizeof(*eeMem));assert(eeMem);
 memset(&cpuRegs,0x5A,sizeof(cpuRegs));memset(&fpuRegs,0x6B,sizeof(fpuRegs));
 cpuRegs.pc=TTT_POSE_NATIVE_ENTRY+4;cpuRegs.code=TTT_POSE_BREAK_ENTRY;cpuRegs.branch=0;
 before=cpuRegs;fp=fpuRegs;lrps2_ttt_pose_break_hook=NULL;
 intBREAK();assert(exceptions==1&&cpuRegs.pc==TTT_POSE_NATIVE_ENTRY);
 lrps2_ttt_pose_break_hook=hook;cpuRegs=before;handled=0;intBREAK();assert(exceptions==2&&hookcalls==1);
 cpuRegs=before;handled=0xF8410;expected=before;expected.pc=handled;
 intBREAK();assert(exceptions==2&&hookcalls==2&&!memcmp(&cpuRegs,&expected,sizeof(cpuRegs))&&!memcmp(&fpuRegs,&fp,sizeof(fp)));
 cpuRegs=before;cpuRegs.branch=1;intBREAK();assert(exceptions==3&&lastbd==1&&hookcalls==2);
 cpuRegs=before;cpuRegs.code=13;intBREAK();assert(exceptions==4&&hookcalls==2);
 cpuRegs=before;cpuRegs.code=TTT_USA1_POSE_BREAK_ENTRY;expected=cpuRegs;expected.pc=handled;
 intBREAK();assert(exceptions==4&&hookcalls==3&&!memcmp(&cpuRegs,&expected,sizeof(cpuRegs)));
 cpuRegs=before;cpuRegs.pc=TTT_POSE_NATIVE_POST+4;cpuRegs.code=TTT_USA1_POSE_BREAK_POST;expected=cpuRegs;expected.pc=handled;
 intBREAK();assert(exceptions==4&&hookcalls==4&&!memcmp(&cpuRegs,&expected,sizeof(cpuRegs)));
 cpuRegs=before;cpuRegs.code=TTT_USA1_POSE_BREAK_ENTRY;cpuRegs.branch=1;
 intBREAK();assert(exceptions==5&&lastbd==1&&hookcalls==4);
 cpuRegs=before;cpuRegs.code=TTT_PAL_POSE_BREAK_ENTRY;expected=cpuRegs;expected.pc=handled;
 intBREAK();assert(exceptions==5&&hookcalls==5&&!memcmp(&cpuRegs,&expected,sizeof(cpuRegs)));
 cpuRegs=before;cpuRegs.pc=TTT_POSE_NATIVE_POST+4;cpuRegs.code=TTT_PAL_POSE_BREAK_POST;expected=cpuRegs;expected.pc=handled;
 intBREAK();assert(exceptions==5&&hookcalls==6&&!memcmp(&cpuRegs,&expected,sizeof(cpuRegs)));
 cpuRegs=before;cpuRegs.code=TTT_PAL_POSE_BREAK_ENTRY;cpuRegs.branch=1;
 intBREAK();assert(exceptions==6&&lastbd==1&&hookcalls==6);
 cpuRegs=before;cpuRegs.code=TTT_JP3_POSE_BREAK_ENTRY;expected=cpuRegs;expected.pc=handled;
 intBREAK();assert(exceptions==6&&hookcalls==7&&!memcmp(&cpuRegs,&expected,sizeof(cpuRegs)));
 cpuRegs=before;cpuRegs.pc=TTT_POSE_NATIVE_POST+4;cpuRegs.code=TTT_JP3_POSE_BREAK_POST;expected=cpuRegs;expected.pc=handled;
 intBREAK();assert(exceptions==6&&hookcalls==8&&!memcmp(&cpuRegs,&expected,sizeof(cpuRegs)));
 cpuRegs=before;cpuRegs.code=TTT_JP3_POSE_BREAK_ENTRY;cpuRegs.branch=1;
 intBREAK();assert(exceptions==7&&lastbd==1&&hookcalls==8);
 free(eeMem);puts("tttnativebreak: exact register preservation, ordinary BREAK, declined service and delay-slot exceptions passed");return 0;
}
