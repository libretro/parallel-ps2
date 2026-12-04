#include "Switch2Jit.h"

#include <kaihen.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>

extern retro_log_printf_t log_cb;

/* One per code cache (SWITCH2_JIT_SLOTS); a self-test's page comes and
 * goes in a slot of its own. */
static Jit s_code[SWITCH2_JIT_SLOTS];
static int s_used[SWITCH2_JIT_SLOTS];

static Jit* find_code(const void* ptr, size_t size)
{
	uintptr_t address = (uintptr_t)ptr;
	unsigned i;
	for (i = 0; i < SWITCH2_JIT_SLOTS; i++)
	{
		uintptr_t base = (uintptr_t)s_code[i].rx_addr;
		if (s_used[i] && address >= base && address - base < s_code[i].size &&
		    size <= s_code[i].size - (address - base))
			return &s_code[i];
	}
	return NULL;
}

void* switch2_jit_alloc(size_t size)
{
	unsigned i;
	Result rc;
	for (i = 0; i < SWITCH2_JIT_SLOTS && s_used[i]; i++)
		;
	if (i == SWITCH2_JIT_SLOTS)
	{
		log_cb(RETRO_LOG_ERROR, "Switch 2 JIT: code cache slots exhausted.\n");
		return NULL;
	}
	memset(&s_code[i], 0, sizeof(s_code[i]));
	rc = jitCreate(&s_code[i], size);
	if (R_FAILED(rc))
	{
		log_cb(RETRO_LOG_ERROR, "Switch 2 JIT: jitCreate failed (0x%x).\n", (unsigned)rc);
		/* libounce retains a mapped object when alias rollback fails. */
		if (s_code[i].src_addr && s_code[i].rw_addr &&
		    s_code[i].rw_addr != s_code[i].src_addr &&
		    s_code[i].type == JitType_SetProcessMemoryPermission)
		{
			rc = jitClose(&s_code[i]);
			if (R_FAILED(rc))
			{
				log_cb(RETRO_LOG_ERROR, "Switch 2 JIT: rollback failed (0x%x).\n", (unsigned)rc);
				abort();
			}
		}
		return NULL;
	}
	if (s_code[i].type != JitType_CodeMemory && s_code[i].rw_addr == s_code[i].src_addr)
	{
		log_cb(RETRO_LOG_ERROR, "Switch 2 JIT: persistent writable alias unavailable.\n");
		rc = jitClose(&s_code[i]);
		if (R_FAILED(rc))
		{
			log_cb(RETRO_LOG_ERROR, "Switch 2 JIT: jitClose failed (0x%x).\n", (unsigned)rc);
			abort();
		}
		return NULL;
	}
	s_used[i] = 1;
	return jitGetRxAddr(&s_code[i]);
}

void switch2_jit_free(void* executable, size_t size)
{
	Jit* code = find_code(executable, size);
	Result rc;
	if (!code || executable != code->rx_addr || size > code->size)
	{
		log_cb(RETRO_LOG_ERROR, "Switch 2 JIT: invalid cache release.\n");
		abort();
	}
	rc = jitClose(code);
	if (R_FAILED(rc))
	{
		log_cb(RETRO_LOG_ERROR, "Switch 2 JIT: jitClose failed (0x%x).\n", (unsigned)rc);
		abort();
	}
	s_used[code - s_code] = 0;
	memset(code, 0, sizeof(*code));
}

void* switch2_jit_writable(void* executable)
{
	Jit* code = find_code(executable, 0);
	if (!code)
	{
		log_cb(RETRO_LOG_ERROR, "Switch 2 JIT: invalid code address.\n");
		abort();
	}
	return (char*)code->rw_addr + ((uintptr_t)executable - (uintptr_t)code->rx_addr);
}

void switch2_jit_publish(const void* start, const void* end)
{
	uintptr_t first = (uintptr_t)start;
	uintptr_t last = (uintptr_t)end;
	Jit* code;
	size_t offset, size;
	Result rc;
	if (last < first || !(code = find_code(start, (size_t)(last - first))))
	{
		log_cb(RETRO_LOG_ERROR, "Switch 2 JIT: invalid publication range.\n");
		abort();
	}
	offset = (size_t)(first - (uintptr_t)code->rx_addr);
	size = (size_t)(last - first);
	if (!size)
		return;
	if (code->type == JitType_CodeMemory)
		armDCacheFlush((char*)code->rw_addr + offset, size);
	else
	{
		rc = kaihenPublishJitAlias(code, offset, (char*)code->rw_addr + offset, size);
		if (R_FAILED(rc))
		{
			log_cb(RETRO_LOG_ERROR, "Switch 2 JIT: publication failed (0x%x).\n", (unsigned)rc);
			abort();
		}
	}
	armICacheInvalidate((void*)start, size);
}
