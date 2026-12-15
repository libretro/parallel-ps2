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

/* The lock-free hand-back list (deferred_list.h). */

#include <string.h>

#include "deferred_list.h"

void granite_deferred_list_init(granite_deferred_list *list, size_t size, size_t align)
{
	if (align < sizeof(void *))
		align = sizeof(void *);
	list->value_offset = (sizeof(granite_deferred_node) + align - 1) & ~(align - 1);
	list->value_size = size;
	granite_slot_pool_init(&list->pool, list->value_offset + size, align);
	retro_atomic_ptr_init(&list->head, NULL);
}

void granite_deferred_list_free(granite_deferred_list *list)
{
	granite_deferred_node *n = granite_deferred_list_take(list);
	while (n)
	{
		granite_deferred_node *next = n->next;
		granite_deferred_list_release(list, n);
		n = next;
	}
	granite_slot_pool_clear(&list->pool);
}

int granite_deferred_list_push(granite_deferred_list *list, const void *value)
{
	granite_deferred_node *n = (granite_deferred_node *)granite_slot_pool_take(&list->pool);
	if (!n)
		return 0;
	memcpy((unsigned char *)n + list->value_offset, value, list->value_size);
	for (;;)
	{
		granite_deferred_node *h = (granite_deferred_node *)retro_atomic_load_acquire_ptr(&list->head);
		n->next = h;
		if (retro_atomic_cas_ptr(&list->head, h, n))
			return 1;
	}
}

granite_deferred_node *granite_deferred_list_take(granite_deferred_list *list)
{
	return (granite_deferred_node *)retro_atomic_exchange_ptr(&list->head, NULL);
}

void *granite_deferred_list_value(const granite_deferred_list *list, granite_deferred_node *node)
{
	return (unsigned char *)node + list->value_offset;
}

void granite_deferred_list_release(granite_deferred_list *list, granite_deferred_node *node)
{
	granite_slot_pool_give(&list->pool, node);
}
