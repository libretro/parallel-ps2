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

void gs_hw_draw_one(gs_renderer_hw* r, gs_hw_edges_found* found)
{
	gs_hw_draw_start d;

	if (!gs_hw_draw_begin(r, &d) || !gs_hw_draw_prepare(r, &d) || !gs_hw_draw_texture(r, &d)
		|| !gs_hw_draw_targets(r, &d) || !gs_hw_draw_source(r, &d))
		return;
	gs_hw_draw_resize(r, &d);
	if (found && d.draw_rt)
	{
		/* (not one that reads the target it draws to: what it read is
		 * drawn over by then) */
		found->edges_drawable = !(d.draw_src && d.draw_src->m_from_target == d.draw_rt);
		found->edges_scale    = d.draw_rt->m_scale;
	}
	gs_hw_draw_finish(r, &d);
}

void gs_hw_draw(gs_renderer_hw* r)
{
	if (!gs_hw_draw_with_edges(r))
		gs_hw_draw_one(r, NULL);
}
