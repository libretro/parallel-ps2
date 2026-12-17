/* Copyright (c) 2017-2026 Hans-Kristian Arntzen
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef GRANITE_HASH_H
#define GRANITE_HASH_H

#include <stddef.h>
#include <stdint.h>
#include <retro_inline.h>

/* Granite's hash, for C and C++ (Granite once had Util::Hasher over it): FNV-1 style over
 * whole values -- each multiplies by the 64-bit FNV prime and is xored
 * in at its own width, so words and bytes of the same memory hash
 * differently. Pipeline cache blobs are checked by it on disk: it does
 * not change. */

typedef uint64_t granite_hash;

/* (0xcbf29ce484222325 and 0x100000001b3, put together: C89 has no
 * 64-bit literal) */
#define GRANITE_HASH_INIT (((granite_hash)0xcbf29ce4u << 32) | 0x84222325u)
#define GRANITE_HASH_PRIME (((granite_hash)0x00000100u << 32) | 0x000001b3u)

/* one value of any width, as a uint64_t (a signed one sign-extended, as
 * C++'s conversions had it) */
static INLINE granite_hash granite_hash_value(granite_hash h, uint64_t value)
{
	return (h * GRANITE_HASH_PRIME) ^ value;
}

static INLINE granite_hash granite_hash_u32(granite_hash h, uint32_t value)
{
	return granite_hash_value(h, value);
}

static INLINE granite_hash granite_hash_u64(granite_hash h, uint64_t value)
{
	h = granite_hash_u32(h, (uint32_t)(value & 0xffffffffu));
	return granite_hash_u32(h, (uint32_t)(value >> 32));
}

/* size bytes of words, each a value */
static INLINE granite_hash granite_hash_words(granite_hash h, const uint32_t *words, size_t size)
{
	size_t i;
	size /= sizeof(*words);
	for (i = 0; i < size; i++)
		h = granite_hash_value(h, words[i]);
	return h;
}

/* size bytes, each a value */
static INLINE granite_hash granite_hash_bytes(granite_hash h, const uint8_t *bytes, size_t size)
{
	size_t i;
	for (i = 0; i < size; i++)
		h = granite_hash_value(h, bytes[i]);
	return h;
}

#endif
