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

#pragma once

#include <type_traits>
#include "deferred_list.h"

namespace Util
{
/* What any thread hands back for one thread to deal with later: the C
 * list (deferred_list.c), its values plain data copied into its nodes. */
template <typename T>
class DeferredList
{
	static_assert(std::is_trivially_copyable<T>::value, "a deferred value is copied as bytes");

public:
	DeferredList()
	{
		granite_deferred_list_init(&list, sizeof(T), alignof(T));
	}

	DeferredList(const DeferredList &) = delete;
	void operator=(const DeferredList &) = delete;

	~DeferredList()
	{
		granite_deferred_list_free(&list);
	}

	/* False only when no node could be had. */
	bool push(const T &value)
	{
		return granite_deferred_list_push(&list, &value) != 0;
	}

	/* Everything pushed so far, newest first, to @func, on the one
	 * thread that drains. */
	template <typename F>
	void drain(F &&func)
	{
		granite_deferred_node *n = granite_deferred_list_take(&list);
		while (n)
		{
			granite_deferred_node *next = n->next;
			func(*static_cast<const T *>(granite_deferred_list_value(&list, n)));
			granite_deferred_list_release(&list, n);
			n = next;
		}
	}

	/* The whole list, newest first (nullptr for nothing), kept as it is:
	 * value() reads a node, release() gives one back once it is done. */
	granite_deferred_node *take()
	{
		return granite_deferred_list_take(&list);
	}

	T &value(granite_deferred_node *node) const
	{
		return *static_cast<T *>(granite_deferred_list_value(&list, node));
	}

	void release(granite_deferred_node *node)
	{
		granite_deferred_list_release(&list, node);
	}

private:
	granite_deferred_list list;
};
}
