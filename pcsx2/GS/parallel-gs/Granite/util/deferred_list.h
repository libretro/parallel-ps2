/* Copyright (c) 2026 The RetroArch team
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

#ifndef GRANITE_DEFERRED_LIST_H
#define GRANITE_DEFERRED_LIST_H

#include <stddef.h>

#include <retro_atomic.h>

#include "slot_pool.h"

/* What any thread hands back for one thread to deal with later
 * (deferred_list.c): pushed without a lock onto one list, taken off by
 * the thread that drains it, whole, with one exchange. Values are copied
 * into nodes from a slot pool, so a push allocates only when the pool
 * grows. The list taken is newest first.
 *
 * A push links a node onto a stack with a CAS; a take swaps the whole
 * stack out with one exchange. Nothing is ever popped singly, so there is
 * no ABA case: a pusher whose CAS succeeds against a head that was taken
 * and refilled in between has linked onto that head as it now is. */

typedef struct granite_deferred_node
{
	struct granite_deferred_node *next;
} granite_deferred_node;

typedef struct granite_deferred_list
{
	retro_atomic_ptr_t head;
	granite_slot_pool pool;
	size_t value_offset; /* where a node's value starts */
	size_t value_size;
} granite_deferred_list;

#ifdef __cplusplus
extern "C" {
#endif

/* Values of @size bytes aligned to @align (a power of two). */
void granite_deferred_list_init(granite_deferred_list *list, size_t size, size_t align);

/* Anything still on it dropped, and its nodes' memory freed. Nothing may
 * push alongside this. */
void granite_deferred_list_free(granite_deferred_list *list);

/* 0 only when no node could be had. Any thread. */
int granite_deferred_list_push(granite_deferred_list *list, const void *value);

/* Everything pushed so far, newest first (NULL for nothing); the one
 * thread that drains it. */
granite_deferred_node *granite_deferred_list_take(granite_deferred_list *list);

/* A node's value. */
void *granite_deferred_list_value(const granite_deferred_list *list, granite_deferred_node *node);

/* A node given back to the list's pool (its value no longer used). */
void granite_deferred_list_release(granite_deferred_list *list, granite_deferred_node *node);

#ifdef __cplusplus
}
#endif

#endif
