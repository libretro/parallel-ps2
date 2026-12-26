/* SPDX-License-Identifier: LGPL-3.0+ */
#ifndef GS_METAL_OBJC_H
#define GS_METAL_OBJC_H

/* Metal has no C interface: this sends its objects their messages through
 * the Objective-C runtime. objc_msgSend goes on to the method with the
 * arguments as they are, so it is called as what the method is, never as
 * what it is declared. No message here returns a struct.
 *
 * What a call hands out without a reference goes with the innermost
 * autorelease pool: every entry that can meet such an object has one
 * (gs_mtl_pool_new, gs_mtl_pool_drain). */

#include <stddef.h>

#include <objc/message.h>
#include <objc/runtime.h>

#include <retro_inline.h>

#include "common/Pcsx2Defs.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Of libdispatch, whose header has this only where the compiler has
 * blocks. Without a destructor the data is copied. */
extern id dispatch_data_create(const void* buffer, size_t size, void* queue, void* destructor);

typedef unsigned long gs_mtl_uint; /* NSUInteger */

/* From Metal's headers */
#define MTL_FORMAT_R8          10
#define MTL_FORMAT_R16UI       23
#define MTL_FORMAT_R32UI       53
#define MTL_FORMAT_RGBA8       70
#define MTL_FORMAT_RGBA16      110
#define MTL_FORMAT_BC1         130
#define MTL_FORMAT_BC2         132
#define MTL_FORMAT_BC3         134
#define MTL_FORMAT_BC7         152
#define MTL_FORMAT_DEPTH32S8   260
#define MTL_STORAGE_SHARED     0
#define MTL_STORAGE_PRIVATE    2
#define MTL_RESOURCE_STORAGE(m) ((gs_mtl_uint)(m) << 4)
#define MTL_USAGE_SHADER_READ  1
#define MTL_USAGE_TARGET       4
#define MTL_LOAD_DONT_CARE     0
#define MTL_LOAD_LOAD          1
#define MTL_LOAD_CLEAR         2
#define MTL_STORE_DONT_CARE    0
#define MTL_STORE_STORE        1
#define MTL_COMPARE_NEVER      0
#define MTL_COMPARE_EQUAL      2
#define MTL_COMPARE_GREATER    4
#define MTL_COMPARE_GEQUAL     6
#define MTL_COMPARE_ALWAYS     7
#define MTL_STENCIL_KEEP       0
#define MTL_STENCIL_ZERO       1
#define MTL_STENCIL_REPLACE    2
#define MTL_PRIMITIVE_POINT    0
#define MTL_PRIMITIVE_LINE     1
#define MTL_PRIMITIVE_TRIANGLE 3
#define MTL_PRIMITIVE_STRIP    4
#define MTL_INDEX_UINT16       0
#define MTL_STATUS_COMPLETED   4
#define MTL_STATUS_ERROR       5
#define MTL_FAMILY_APPLE1      1001

typedef struct gs_mtl_size { gs_mtl_uint width, height, depth; } gs_mtl_size;
typedef struct gs_mtl_origin { gs_mtl_uint x, y, z; } gs_mtl_origin;
typedef struct gs_mtl_rect { gs_mtl_uint x, y, width, height; } gs_mtl_rect;
typedef struct gs_mtl_color { double red, green, blue, alpha; } gs_mtl_color;
typedef struct gs_mtl_viewport { double x, y, width, height, znear, zfar; } gs_mtl_viewport;

/* (through a variable: a compiler that sees the function called as what it
 * is not declared may make a trap of the call) */
typedef void (*gs_mtl_message_t)(void);
extern gs_mtl_message_t gs_mtl_message;
#define GS_MTL_MESSAGE gs_mtl_message
#define GS_MTL_SEL(name) sel_registerName(name)

static INLINE id gs_mtl_send(id object, const char* name)
{
	return ((id (*)(id, SEL))GS_MTL_MESSAGE)(object, GS_MTL_SEL(name));
}

static INLINE id gs_mtl_send_uint(id object, const char* name, gs_mtl_uint value)
{
	return ((id (*)(id, SEL, gs_mtl_uint))GS_MTL_MESSAGE)(object, GS_MTL_SEL(name), value);
}

static INLINE id gs_mtl_send_id(id object, const char* name, id value)
{
	return ((id (*)(id, SEL, id))GS_MTL_MESSAGE)(object, GS_MTL_SEL(name), value);
}

static INLINE gs_mtl_uint gs_mtl_get_uint(id object, const char* name)
{
	return ((gs_mtl_uint (*)(id, SEL))GS_MTL_MESSAGE)(object, GS_MTL_SEL(name));
}

static INLINE bool gs_mtl_get_bool(id object, const char* name)
{
	return ((BOOL (*)(id, SEL))GS_MTL_MESSAGE)(object, GS_MTL_SEL(name)) != 0;
}

static INLINE void gs_mtl_set(id object, const char* name, gs_mtl_uint value)
{
	((void (*)(id, SEL, gs_mtl_uint))GS_MTL_MESSAGE)(object, GS_MTL_SEL(name), value);
}

static INLINE void gs_mtl_set_bool(id object, const char* name, bool value)
{
	((void (*)(id, SEL, BOOL))GS_MTL_MESSAGE)(object, GS_MTL_SEL(name), (BOOL)(value ? 1 : 0));
}

static INLINE void gs_mtl_set_float(id object, const char* name, float value)
{
	((void (*)(id, SEL, float))GS_MTL_MESSAGE)(object, GS_MTL_SEL(name), value);
}

static INLINE void gs_mtl_set_double(id object, const char* name, double value)
{
	((void (*)(id, SEL, double))GS_MTL_MESSAGE)(object, GS_MTL_SEL(name), value);
}

static INLINE void gs_mtl_set_id(id object, const char* name, id value)
{
	((void (*)(id, SEL, id))GS_MTL_MESSAGE)(object, GS_MTL_SEL(name), value);
}

/* Whether the system is new enough to have a method */
static INLINE bool gs_mtl_responds(id object, const char* name)
{
	return ((BOOL (*)(id, SEL, SEL))GS_MTL_MESSAGE)(object, GS_MTL_SEL("respondsToSelector:"), GS_MTL_SEL(name)) != 0;
}

/* A new object, the caller's to release */
static INLINE id gs_mtl_new(const char* name)
{
	return gs_mtl_send((id)objc_getClass(name), "new");
}

static INLINE void gs_mtl_release(id* object)
{
	if (*object)
		gs_mtl_send(*object, "release");
	*object = NULL;
}

static INLINE id gs_mtl_pool_new(void)
{
	return gs_mtl_new("NSAutoreleasePool");
}

static INLINE void gs_mtl_pool_drain(id pool)
{
	gs_mtl_send(pool, "drain");
}

static INLINE id gs_mtl_string(const char* text)
{
	return ((id (*)(id, SEL, const char*))GS_MTL_MESSAGE)((id)objc_getClass("NSString"),
		GS_MTL_SEL("stringWithUTF8String:"), text);
}

/* What an NSError says; valid until the pool goes */
static INLINE const char* gs_mtl_error_text(id error)
{
	id text = error ? gs_mtl_send(error, "localizedDescription") : NULL;
	return text ? (const char*)gs_mtl_send(text, "UTF8String") : "no reason given";
}

#ifdef __cplusplus
}
#endif

#endif
