/* Shared first-pass flag dependencies. A MAC read and a STATUS read have
 * separate consumers even when their values come from the same FMAC. */
#pragma once

static __ri void flagSet(mV, bool setMacFlag)
{
	int curPC = iPC;
	int calcOPS = 0;
	int i;
	int j;

	/* Check which ops need to do the flag settings, also check for runs of ops as they can do multiple calculations to get the sticky status flags (VP2) */
	/* Make sure we get the last 4 calculations (Bloody Roar 3, possibly others) */
	for (i = mVUcount, j = 0; i > 0; i--, j++)
	{
		j += mVUstall;
		incPC(-2);

		if (calcOPS >= 4 && mVUup.VF_write.reg)
			break;

		if (sFLAG.doFlag && (j >= 3))
		{
			if (setMacFlag)
				mFLAG.doFlag = 1;
			/* A VU1 MAC-only consumer does not make STATUS live under the flag hack.
			 * VU0 remains unchanged: the EE can read its STATUS through COP2. */
			if (!setMacFlag || !mVUsFlagHack || !mVU->index)
				sFLAG.doNonSticky = 1;
			calcOPS++;
		}
	}

	iPC = curPC;
	setCode();
}
