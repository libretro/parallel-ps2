/* SPDX-FileCopyrightText: 2024 Arntzen Software AS
 * SPDX-FileContributor: Hans-Kristian Arntzen
 * SPDX-FileContributor: Runar Heyer
 * SPDX-License-Identifier: LGPL-3.0+ */

/* A VRAM transfer as the renderer queues it: BITBLTBUF, TRXPOS, TRXREG
 * and TRXDIR (their fields as the GS lays them out, and their 64 bits)
 * and the host's data for a host transfer. gs_registers.hpp's
 * BITBLTBUFBits, TRXPOSBits, TRXREGBits and TRXDIRBits are these, and
 * the renderer's CopyDescriptor is pgs_copy_descriptor. MSVC C89. */

#ifndef PGS_COPY_H_
#define PGS_COPY_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
namespace ParallelGS {
extern "C" {
#endif

struct pgs_bitbltbuf_bits
{
	unsigned int SBP : 14;
	unsigned int : 2;
	unsigned int SBW : 6;
	unsigned int : 2;
	unsigned int SPSM : 6;
	unsigned int : 2;
	unsigned int DBP : 14;
	unsigned int : 2;
	unsigned int DBW : 6;
	unsigned int : 2;
	unsigned int DPSM : 6;
	unsigned int : 2;
};

struct pgs_trxdir_bits
{
	unsigned int XDIR : 2;
	unsigned int : 30;
	unsigned int : 32;
};

struct pgs_trxpos_bits
{
	unsigned int SSAX : 11;
	unsigned int : 5;
	unsigned int SSAY : 11;
	unsigned int : 5;
	unsigned int DSAX : 11;
	unsigned int : 5;
	unsigned int DSAY : 11;
	unsigned int DIR : 2;
	unsigned int : 3;
};

struct pgs_trxreg_bits
{
	unsigned int RRW : 12;
	unsigned int : 20;
	unsigned int RRH : 12;
	unsigned int : 20;
};

typedef struct pgs_copy_descriptor
{
	union { struct pgs_bitbltbuf_bits desc; uint64_t bits; } bitbltbuf;
	union { struct pgs_trxpos_bits desc; uint64_t bits; } trxpos;
	union { struct pgs_trxreg_bits desc; uint64_t bits; } trxreg;
	union { struct pgs_trxdir_bits desc; uint64_t bits; } trxdir;

	/* a host transfer's data: what of it there is, from where in the
	 * transfer, and what the transfer takes in all */
	const void *host_data;
	size_t host_data_size;
	size_t host_data_size_offset;
	size_t host_data_size_required;
	uint8_t needs_shadow_vram;
} pgs_copy_descriptor;

#ifdef __cplusplus
}
}
#endif

#endif
