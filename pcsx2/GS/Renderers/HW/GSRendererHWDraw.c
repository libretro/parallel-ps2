/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2021 PCSX2 Dev Team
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

/* A draw (GSRendererHW::Draw): its parts in turn, each handing the next
 * what it found in d, until one finds the draw done. */

#include "common/Pcsx2Defs.h"

#include "GSRendererHWState.h"

void gs_hw_draw(gs_renderer_hw* r)
{
	gs_hw_draw_start d;

	if (!gs_hw_draw_begin(r, &d) || !gs_hw_draw_prepare(r, &d) || !gs_hw_draw_texture(r, &d)
		|| !gs_hw_draw_targets(r, &d) || !gs_hw_draw_source(r, &d))
		return;
	gs_hw_draw_resize(r, &d);
	gs_hw_draw_finish(r, &d);
}
