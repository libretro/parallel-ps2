/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2023 PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef GS_WRAPPED_MEMORY_H
#define GS_WRAPPED_MEMORY_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Normally size bytes mapped repeat times over. On Switch 2 the allocation
 * is only size bytes and the GS consumers wrap their addresses explicitly. */
void* GSAllocateWrappedMemory(size_t size, size_t repeat);
void GSFreeWrappedMemory(void* ptr, size_t size, size_t repeat);

#ifdef __cplusplus
}
#endif

#endif
