#include <kaihen.h>
#include <libretro.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include "arm64/Switch2Jit.h"

static unsigned char rx[3][64], rw[3][64], source[3][64];
static unsigned creates, closes, publishes, flushes, invalidates;
static int mode, fail_publish, fail_create;
static void* last_flush;
static void* last_invalidate;
static size_t last_size;

static void logger(enum retro_log_level level, const char* fmt, ...)
{
	(void)level;
	(void)fmt;
}
retro_log_printf_t log_cb = logger;

Result jitCreate(Jit* code, size_t size)
{
	unsigned n = creates++;
	if (n >= 3 || size > 64)
		return 1;
	code->size = 64;
	code->type = mode == 2 ? JitType_CodeMemory : JitType_SetProcessMemoryPermission;
	code->rx_addr = rx[n];
	code->src_addr = source[n];
	code->rw_addr = mode == 1 ? code->src_addr : rw[n];
	if (fail_create)
		return 1;
	return 0;
}
Result jitClose(Jit* code) { (void)code; closes++; return 0; }
Result kaihenPublishJitAlias(Jit* code, size_t offset, const void* bytes, size_t size)
{
	publishes++;
	if (fail_publish)
		return 1;
	memcpy((char*)code->rx_addr + offset, bytes, size);
	return 0;
}
void armDCacheFlush(void* addr, size_t size) { flushes++; last_flush = addr; last_size = size; }
void armICacheInvalidate(void* addr, size_t size) { invalidates++; last_invalidate = addr; last_size = size; }

static int failed;
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "switch2jit: failed line %d: %s\n", __LINE__, #expr); failed = 1; } } while (0)

static void check_bad_publish(void* start, void* end, int fail)
{
	int status;
	pid_t child = fork();
	CHECK(child >= 0);
	if (child == 0)
	{
		fail_publish = fail;
		switch2_jit_publish(start, end);
		_exit(0);
	}
	if (child > 0)
	{
		CHECK(waitpid(child, &status, 0) == child);
		CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
	}
}

int main(void)
{
	unsigned char* first;
	unsigned char* second;
	unsigned char* p;
	first = (unsigned char*)switch2_jit_alloc(32);
	second = (unsigned char*)switch2_jit_alloc(32);
	CHECK(first == rx[0] && second == rx[1]);
	CHECK(switch2_jit_alloc(32) == NULL && creates == 2);
	p = (unsigned char*)switch2_jit_writable(first + 7);
	CHECK(p == rw[0] + 7);
	p[0] = 0x12; p[1] = 0x34;
	switch2_jit_publish(first + 7, first + 9);
	CHECK(publishes == 1 && rx[0][7] == 0x12 && rx[0][8] == 0x34);
	CHECK(invalidates == 1 && last_invalidate == first + 7 && last_size == 2);
	check_bad_publish(first + 63, first + 65, 0);
	check_bad_publish(first, first + 1, 1);
	switch2_jit_free(first, 32);
	switch2_jit_free(second, 32);
	CHECK(closes == 2);

	mode = 1;
	CHECK(switch2_jit_alloc(32) == NULL && closes == 3);
	creates = 0;
	mode = 0;
	fail_create = 1;
	CHECK(switch2_jit_alloc(32) == NULL && closes == 4);
	creates = 0;
	fail_create = 0;
	mode = 2;
	first = (unsigned char*)switch2_jit_alloc(32);
	switch2_jit_publish(first + 5, first + 8);
	CHECK(flushes == 1 && last_flush == rw[0] + 5);
	CHECK(invalidates == 2 && last_invalidate == first + 5 && last_size == 3);
	switch2_jit_free(first, 32);
	if (!failed)
		puts("switch2jit: passed");
	return failed;
}
