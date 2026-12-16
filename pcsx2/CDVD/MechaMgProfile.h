/* SPDX-License-Identifier: LGPL-3.0-or-later
 * Shared bounded, streaming parser for user-supplied decoded key fields.
 * No secrets or I/O ownership here. The caller owns the stream and output.
 */
#ifndef MECHA_MG_PROFILE_H
#define MECHA_MG_PROFILE_H
#include <stddef.h>
#include <string.h>
#include "MechaMg.h"

typedef struct MgProfileField
{
	const char* name;
	size_t offset, size;
	int optional;
} MgProfileField;
#define MG_PROFILE_FIELD(n, opt) { #n, offsetof(MechaMgKeyStore, n), sizeof(((MechaMgKeyStore*)0)->n), opt }
static const MgProfileField mg_profile_fields[] = {
	MG_PROFILE_FIELD(CardKeyLow, 0), MG_PROFILE_FIELD(CardKeyHi, 0),
	MG_PROFILE_FIELD(CardKey2Low, 0), MG_PROFILE_FIELD(CardKey2Hi, 0),
	MG_PROFILE_FIELD(CardIV, 0), MG_PROFILE_FIELD(CardIV2, 0),
	MG_PROFILE_FIELD(KbitMasterKey, 0), MG_PROFILE_FIELD(KcMasterKey, 0),
	MG_PROFILE_FIELD(KbitIv, 0), MG_PROFILE_FIELD(KcIv, 0),
	MG_PROFILE_FIELD(icvps2LowKey, 1), MG_PROFILE_FIELD(icvps2HiKey, 1),
	MG_PROFILE_FIELD(icvps2LowIV, 1), MG_PROFILE_FIELD(icvps2HiIV, 1),
	MG_PROFILE_FIELD(SignatureMasterKey, 0), MG_PROFILE_FIELD(SignatureHashKey, 0),
	MG_PROFILE_FIELD(RootSigHashKey, 0), MG_PROFILE_FIELD(RootSigMasterKey, 0),
	MG_PROFILE_FIELD(ContentIV, 0), MG_PROFILE_FIELD(ContentTableIV, 0), MG_PROFILE_FIELD(ChallengeIV, 0)
};
#define MG_PROFILE_FIELD_COUNT (sizeof(mg_profile_fields) / sizeof(mg_profile_fields[0]))

static int mg_profile_space(int c)
{
	return c == ' ' || c == '\t' || c == '\r';
}

static int mg_profile_nibble(int c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static int mg_profile_parse(void* context, int (*next)(void*), MechaMgKeyStore* out,
	int dvd_only, unsigned long* error_line, const char** missing)
{
	char line[256], *p, *end, *eq;
	unsigned char seen[MG_PROFILE_FIELD_COUNT];
	size_t n, i, count;
	unsigned long number;
	int c, hi, lo, ok;
	memset(seen, 0, sizeof(seen));
	memset(out, 0, sizeof(*out));
	*missing = NULL;
	*error_line = 0;
	ok = 1;
	number = 0;
	for (;;)
	{
		n = 0;
		while ((c = next(context)) >= 0 && c != '\n')
		{
			if (n == sizeof(line) - 1 || c == 0 || c > 127) { ok = 0; break; }
			line[n++] = (char)c;
		}
		if (!ok || (c < 0 && n == 0)) break;
		number++;
		line[n] = 0;
		p = strchr(line, '#');
		if (p) *p = 0;
		p = line;
		while (mg_profile_space(*p)) p++;
		if (!*p) continue;
		eq = strchr(p, '=');
		if (!eq) { ok = 0; break; }
		end = eq;
		while (end > p && mg_profile_space(end[-1])) end--;
		*end = 0;
		for (i = 0; i < MG_PROFILE_FIELD_COUNT; i++)
			if (!strcmp(p, mg_profile_fields[i].name)) break;
		if (i == MG_PROFILE_FIELD_COUNT || seen[i]) { ok = 0; break; }
		p = eq + 1;
		count = 0;
		hi = -1;
		for (; *p; p++)
		{
			if (mg_profile_space(*p)) continue;
			lo = mg_profile_nibble(*p);
			if (lo < 0) { ok = 0; break; }
			if (hi < 0) hi = lo;
			else
			{
				if (count >= mg_profile_fields[i].size) { ok = 0; break; }
				((unsigned char*)out)[mg_profile_fields[i].offset + count++] = (unsigned char)(hi * 16 + lo);
				hi = -1;
			}
		}
		if (!ok || hi >= 0 || count != mg_profile_fields[i].size) { ok = 0; break; }
		seen[i] = 1;
	}
	if (!ok)
	{
		*error_line = number + (n == sizeof(line) - 1);
		return 0;
	}
	for (i = 0; i < MG_PROFILE_FIELD_COUNT; i++)
	{
		if (!seen[i] && !(dvd_only && mg_profile_fields[i].optional))
		{
			*missing = mg_profile_fields[i].name;
			return 0;
		}
	}
	return 1;
}


#endif
