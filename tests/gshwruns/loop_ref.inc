/* RenderRuns run loop before the first-run restore and zero rebase were
 * dropped, cut verbatim from GSRendererHW.cpp (fdc8cb24e) by extract.py */
	memcpy(&m_runs_conf, &m_conf, sizeof(m_runs_conf));
	p0 = 0;
	r = 0;
	while (p0 < prims)
	{
		p1 = p0 + 1;
		if (!each)
		{
			p1 = prims;
			while (r < m_af_seg_count)
			{
				k = m_af_seg_start[r++] / m_runs_n_gs;
				if (k > p0)
				{
					p1 = (k < prims) ? k : prims;
					break;
				}
			}
		}
		memcpy(&m_conf, &m_runs_conf, sizeof(m_conf));
		/* (the draw list counts runs of the whole draw) */
		m_conf.drawlist = nullptr;
		m_conf.drawlist_count = 0;
		m_conf.nindices = (p1 - p0) * ipp;
		if (expand)
		{
			/* Expanded in the vertex shader: the vertices in order, so
			 * many a primitive, and no index list. */
			vmin = p0 * vpp;
			vmax = p1 * vpp - 1;
		}
		else
		{
			vmin = m_runs_conf.indices[p0 * ipp];
			vmax = vmin;
			for (k = p0 * ipp; k < p1 * ipp; k++)
			{
				if (m_runs_conf.indices[k] < vmin)
					vmin = m_runs_conf.indices[k];
				if (m_runs_conf.indices[k] > vmax)
					vmax = m_runs_conf.indices[k];
			}
		}
		if (p0 > 0)
			RefreshRunsCopy(vmin, vmax);
		if (expand || rebase)
		{
			m_conf.verts = m_runs_conf.verts + vmin;
			m_conf.nverts = vmax - vmin + 1;
		}
		if (rebase)
		{
			for (k = p0 * ipp; k < p1 * ipp; k++)
				m_runs_index[k - p0 * ipp] = static_cast<u16>(m_runs_conf.indices[k] - vmin);
			m_conf.indices = m_runs_index;
		}
		else if (!expand)
			m_conf.indices = m_runs_conf.indices + p0 * ipp;
		g_gs_device->RenderHW(m_conf);
		p0 = p1;
	}
	memcpy(&m_conf, &m_runs_conf, sizeof(m_conf));
