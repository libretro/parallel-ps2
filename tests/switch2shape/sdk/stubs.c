/* Link-time stand-ins for the libounce entry points the core calls, so the
 * Switch 2 configuration links with every other symbol resolved. Never
 * run. */
#include "switch.h"
#include "kaihen.h"

Result threadCreate(Thread* t, ThreadFunc entry, void* arg, void* stack_mem, size_t stack_sz, int prio, int cpuid)
{ (void)t; (void)entry; (void)arg; (void)stack_mem; (void)stack_sz; (void)prio; (void)cpuid; return 1; }
Result threadStart(Thread* t) { (void)t; return 1; }
Result threadWaitForExit(Thread* t) { (void)t; return 1; }
Result threadClose(Thread* t) { (void)t; return 1; }
Thread* threadGetSelf(void) { return NULL; }
void mutexInit(Mutex* m) { *m = 0; }
void mutexLock(Mutex* m) { (void)m; }
bool mutexTryLock(Mutex* m) { (void)m; return true; }
void mutexUnlock(Mutex* m) { (void)m; }
void condvarInit(CondVar* c) { *c = 0; }
Result condvarWait(CondVar* c, Mutex* m) { (void)c; (void)m; return 1; }
Result condvarWaitTimeout(CondVar* c, Mutex* m, uint64_t timeout) { (void)c; (void)m; (void)timeout; return 1; }
Result condvarWakeOne(CondVar* c) { (void)c; return 0; }
Result condvarWakeAll(CondVar* c) { (void)c; return 0; }
Result svcWaitSynchronizationSingle(Handle handle, int64_t timeout) { (void)handle; (void)timeout; return 1; }
Result svcGetThreadPriority(int32_t* priority, Handle handle) { (void)handle; *priority = 0; return 0; }
Result svcSetThreadPriority(Handle handle, uint32_t priority) { (void)handle; (void)priority; return 0; }
void svcSleepThread(int64_t nano) { (void)nano; }
Result svcWaitForAddress(void* address, uint32_t arb_type, int64_t value, int64_t timeout)
{ (void)address; (void)arb_type; (void)value; (void)timeout; return 1; }
Result svcSignalToAddress(void* address, uint32_t signal_type, int32_t value, int32_t count)
{ (void)address; (void)signal_type; (void)value; (void)count; return 0; }
uint64_t svcGetSystemTick(void) { return 0; }
uint64_t armGetSystemTick(void) { return 0; }
uint64_t armGetSystemTickFreq(void) { return 19200000; }
bool hosversionAtLeast(uint8_t major, uint8_t minor, uint8_t micro) { (void)major; (void)minor; (void)micro; return true; }

Result jitCreate(Jit* j, size_t size) { (void)j; (void)size; return 1; }
Result jitClose(Jit* j) { (void)j; return 0; }
void* jitGetRxAddr(Jit* j) { return j->rx_addr; }
Result kaihenPublishJitAlias(Jit* j, size_t offset, const void* src, size_t size)
{ (void)j; (void)offset; (void)src; (void)size; return 1; }
void armDCacheFlush(void* addr, size_t size) { (void)addr; (void)size; }
void armICacheInvalidate(void* addr, size_t size) { (void)addr; (void)size; }
