/* C89 overlap decision, compiled for each memory shape. The legacy
 * instantiation keeps its original depth decode and overlap calls.
 * This template defines no declarations until its includer names it. */
#ifdef GS_TR_NAME
GS_TR_LINKAGE int GS_TR_NAME(const gs_transfer_overlap* o, bool req_write, bool req_read)
{
	const GIFRegBITBLTBUF* b = o->blit;
	const gs_drawing_regs* c = o->prev_ctx;
	const int w              = (int)o->reg->RRW;
	const int h              = (int)o->reg->RRH;
	const gs_recti wr        = gs_tr_rect((int)o->pos->DSAX, (int)o->pos->DSAY, w, h);
	const gs_recti rr        = gs_tr_rect((int)o->pos->SSAX, (int)o->pos->SSAY, w, h);
	const u32 frame_bp       = (u32)c->FRAME.FBP << 5;
	const u32 zbuf_bp        = (u32)GS_TR_DEPTH_PAGE(c) << 5;
	u32 frame_mask;
	bool frame_required, zbuf_required;

	/* Only a draw queued is flushed, when the transfer touches what it
	 * reads or writes: Fast & Furious, Assault Suits Valken, Tomb Raider -
	 * Angel of Darkness's menu (TBP != DBP but overlapping); Cartoon
	 * Network writes its own Z buffer mid draw; Alias wraps its
	 * transfers */
	if (o->index_count == 0)
		return 0;

	if (req_write && o->prev_tme)
	{
		gs_recti tr = gs_transfer_tex0_rect(c);

		if (c->FRAME.FBW == 1 && (u32)(tr.z - tr.x) > (u32)(c->TEX0.TBW * 64))
		{
			const gs_recti vr = gs_tr_vertex_tex_rect(o);
			gs_recti_clamp_into(&tr, &vr);
		}

		if (GS_TR_OVERLAP(b->DBP, b->DBW, b->DPSM, &wr, c->TEX0.TBP0, c->TEX0.TBW, c->TEX0.PSM, &tr))
			return GS_FLUSH_UPLOADDIRTYTEX;

		/* and the mip levels, down from the last */
		if (c->TEX1.MXL > 0 && c->TEX1.MMIN >= 2 && c->TEX1.MMIN <= 5)
		{
			u32 bp[7], bw[7];
			int lod;

			bp[0] = bw[0] = 0;
			bp[1] = c->MIPTBP1.TBP1;
			bw[1] = c->MIPTBP1.TBW1;
			bp[2] = c->MIPTBP1.TBP2;
			bw[2] = c->MIPTBP1.TBW2;
			bp[3] = c->MIPTBP1.TBP3;
			bw[3] = c->MIPTBP1.TBW3;
			bp[4] = c->MIPTBP2.TBP4;
			bw[4] = c->MIPTBP2.TBW4;
			bp[5] = c->MIPTBP2.TBP5;
			bw[5] = c->MIPTBP2.TBW5;
			bp[6] = c->MIPTBP2.TBP6;
			bw[6] = c->MIPTBP2.TBW6;

			for (lod = (c->TEX1.MXL > 6) ? 0 : (int)c->TEX1.MXL; lod >= 1; lod--)
			{
				gs_recti lr;
				lr.x = tr.x >> lod;
				lr.y = tr.y >> lod;
				lr.z = tr.z >> lod;
				lr.w = tr.w >> lod;
				if (GS_TR_OVERLAP(b->DBP, b->DBW, b->DPSM, &wr, bp[lod], bw[lod], c->TEX0.PSM, &lr))
					return GS_FLUSH_UPLOADDIRTYTEX;
			}
		}
	}

	frame_mask     = gs_psm[c->FRAME.PSM].fmsk;
	frame_required = (!(c->TEST.ATE && c->TEST.ATST == 0 && (c->TEST.AFAIL == 2 || c->TEST.AFAIL == 0)) &&
		((c->FRAME.FBMSK & frame_mask) != frame_mask)) || c->TEST.DATE;
	if (frame_required)
	{
		/* (a read compares the destination's base too, as it always has) */
		if ((req_write && (b->DBP == frame_bp ||
				GS_TR_OVERLAP(b->DBP, b->DBW, b->DPSM, &wr, frame_bp, c->FRAME.FBW, c->FRAME.PSM, o->draw_rect))) ||
			(req_read && (b->DBP == frame_bp ||
				GS_TR_OVERLAP(b->SBP, b->SBW, b->SPSM, &rr, frame_bp, c->FRAME.FBW, c->FRAME.PSM, o->draw_rect))))
			return req_write ? (req_read ? GS_FLUSH_LOCALTOLOCALMOVE : GS_FLUSH_UPLOADDIRTYFRAME) : GS_FLUSH_DOWNLOADFIFO;
	}

	zbuf_required = (!(c->TEST.ATE && c->TEST.ATST == 0 && c->TEST.AFAIL != 2) && !c->ZBUF.ZMSK) ||
		(c->TEST.ZTE && c->TEST.ZTST > ZTST_ALWAYS);
	if (zbuf_required)
	{
		if ((req_write && (b->DBP == zbuf_bp ||
				GS_TR_OVERLAP(b->DBP, b->DBW, b->DPSM, &wr, zbuf_bp, c->FRAME.FBW, c->ZBUF.PSM, o->draw_rect))) ||
			(req_read && (b->DBP == zbuf_bp ||
				GS_TR_OVERLAP(b->SBP, b->SBW, b->SPSM, &rr, zbuf_bp, c->FRAME.FBW, c->ZBUF.PSM, o->draw_rect))))
			return req_write ? (req_read ? GS_FLUSH_LOCALTOLOCALMOVE : GS_FLUSH_UPLOADDIRTYZBUF) : GS_FLUSH_DOWNLOADFIFO;
	}

	return 0;
}
#endif
