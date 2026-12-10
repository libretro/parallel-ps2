/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef VN_PIPELINE_THREADS_H
#define VN_PIPELINE_THREADS_H
#include <string.h>
#if defined(_MSC_VER)
#define VN_THREAD_INLINE static __inline
#else
#define VN_THREAD_INLINE static __inline__
#endif
/* Names published by the core's Vulkan and paraLLEl-GS builders. */
VN_THREAD_INLINE int vn_pipeline_compile_thread(const char* name)
{
	return name && (!strcmp(name, "VK-Warm") || !strncmp(name, "PGS-Compile", 11) ||
		!strncmp(name, "PGS-Variant", 11));
}
#undef VN_THREAD_INLINE
#endif
