/* Declarations only: the part of libounce's libnx-shaped <switch.h> that
 * libretro-common reaches on a Switch build, enough to compile and link
 * the core in its Switch 2 configuration (tests/switch2shape). Nothing
 * here runs. */
#ifndef SWITCH2SHAPE_SWITCH_H
#define SWITCH2SHAPE_SWITCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t   s8;
typedef int16_t  s16;
typedef int32_t  s32;
typedef int64_t  s64;
typedef uint32_t Result;
typedef uint32_t Handle;
typedef uint32_t Mutex;
typedef uint32_t CondVar;
typedef void (*ThreadFunc)(void*);

typedef struct Thread
{
	Handle handle;
	void*  stack_mem;
	size_t stack_sz;
} Thread;

typedef enum
{
	ArbitrationType_WaitIfLessThan = 0,
	ArbitrationType_DecrementAndWaitIfLessThan = 1,
	ArbitrationType_WaitIfEqual = 2
} ArbitrationType;

typedef enum
{
	SignalType_Signal = 0,
	SignalType_SignalAndIncrementIfEqual = 1,
	SignalType_SignalAndModifyByWaitingCountIfEqual = 2
} SignalType;

#define R_SUCCEEDED(rc) ((rc) == 0)
#define R_FAILED(rc) ((rc) != 0)
#define R_VALUE(rc) (rc)
#define MAKERESULT(module, description) \
	((((module) & 0x1FF)) | ((description) & 0x1FFF) << 9)
#define KERNELRESULT(description) MAKERESULT(1, KernelError_##description)
enum { KernelError_TimedOut = 117, KernelError_Cancelled = 118 };
#define CUR_THREAD_HANDLE 0xFFFF8000u

Result threadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack_mem, size_t stack_sz, int prio, int cpuid);
Result threadStart(Thread* t);
Result threadWaitForExit(Thread* t);
Result threadClose(Thread* t);
Thread* threadGetSelf(void);

void mutexInit(Mutex* m);
void mutexLock(Mutex* m);
bool mutexTryLock(Mutex* m);
void mutexUnlock(Mutex* m);
void condvarInit(CondVar* c);
Result condvarWait(CondVar* c, Mutex* m);
Result condvarWaitTimeout(CondVar* c, Mutex* m, uint64_t timeout);
Result condvarWakeOne(CondVar* c);
Result condvarWakeAll(CondVar* c);

Result svcWaitSynchronizationSingle(Handle handle, int64_t timeout);
Result svcGetThreadPriority(int32_t* priority, Handle handle);
Result svcSetThreadPriority(Handle handle, uint32_t priority);
void svcSleepThread(int64_t nano);
Result svcWaitForAddress(void* address, uint32_t arb_type, int64_t value, int64_t timeout);
Result svcSignalToAddress(void* address, uint32_t signal_type, int32_t value, int32_t count);
uint64_t svcGetSystemTick(void);
uint64_t armGetSystemTick(void);
uint64_t armGetSystemTickFreq(void);
bool hosversionAtLeast(uint8_t major, uint8_t minor, uint8_t micro);

#endif
