/* SPDX-License-Identifier: LGPL-3.0-or-later
 * Convert user-supplied decoded retail material into the existing loader's
 * container. No console secrets, firmware, or network access are included.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <io.h>
#define open _open
#define close _close
#define write _write
#define unlink _unlink
#define CREATE_FLAGS (_O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY)
#define CREATE_MODE (_S_IREAD | _S_IWRITE)
#define IS_DIRECTORY(mode) (((mode) & _S_IFMT) == _S_IFDIR)
#else
#include <unistd.h>
#define CREATE_FLAGS (O_WRONLY | O_CREAT | O_EXCL)
#define CREATE_MODE 0600
#define IS_DIRECTORY(mode) S_ISDIR(mode)
#endif
#include "pcsx2/CDVD/MechaMg.h"
#include "pcsx2/CDVD/MgDes.h"

typedef struct Field
{
	const char* name;
	size_t offset, size;
	int optional;
} Field;
#define FIELD(n, opt) { #n, offsetof(MechaMgKeyStore, n), sizeof(((MechaMgKeyStore*)0)->n), opt }
static const Field fields[] = {
	FIELD(CardKeyLow, 0), FIELD(CardKeyHi, 0),
	FIELD(CardKey2Low, 0), FIELD(CardKey2Hi, 0),
	FIELD(CardIV, 0), FIELD(CardIV2, 0),
	FIELD(KbitMasterKey, 0), FIELD(KcMasterKey, 0),
	FIELD(KbitIv, 0), FIELD(KcIv, 0),
	FIELD(icvps2LowKey, 1), FIELD(icvps2HiKey, 1),
	FIELD(icvps2LowIV, 1), FIELD(icvps2HiIV, 1),
	FIELD(SignatureMasterKey, 0), FIELD(SignatureHashKey, 0),
	FIELD(RootSigHashKey, 0), FIELD(RootSigMasterKey, 0),
	FIELD(ContentIV, 0), FIELD(ContentTableIV, 0), FIELD(ChallengeIV, 0)
};
#define FIELD_COUNT (sizeof(fields) / sizeof(fields[0]))
/* Fixed, bounded CLI storage; no file is slurped or parsed into a second tree. */
static MechaMgKeyStore keys;
static unsigned char store[1024], cards[96], wrapper[16];
static char paths[3][4096];
static const char* names[] = {
	MECHA_MG_ENC_KEYSTORE_FILE, MECHA_MG_CARD_KEYSTORE_FILE,
	MECHA_MG_KEYSTORE_KEY_FILE
};

static int space_char(int c)
{
	return c == ' ' || c == '\t' || c == '\r';
}

static int nibble(int c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

static int read_keys(const char* path, int dvd_only)
{
	FILE* f;
	char line[256], *p, *end, *eq;
	unsigned char seen[FIELD_COUNT];
	size_t n, i, count;
	unsigned long number;
	int c, hi, lo, ok;
	memset(seen, 0, sizeof(seen));
	f = fopen(path, "rb");
	if (!f) { fprintf(stderr, "Cannot open input file.\n"); return 0; }
	ok = 1;
	number = 0;
	for (;;)
	{
		n = 0;
		while ((c = fgetc(f)) != EOF && c != '\n')
		{
			if (n == sizeof(line) - 1 || c == 0 || c > 127) { ok = 0; break; }
			line[n++] = (char)c;
		}
		if (!ok || (c == EOF && n == 0)) break;
		number++;
		line[n] = 0;
		p = strchr(line, '#');
		if (p) *p = 0;
		p = line;
		while (space_char(*p)) p++;
		if (!*p) continue;
		eq = strchr(p, '=');
		if (!eq) { ok = 0; break; }
		end = eq;
		while (end > p && space_char(end[-1])) end--;
		*end = 0;
		for (i = 0; i < FIELD_COUNT; i++)
			if (!strcmp(p, fields[i].name)) break;
		if (i == FIELD_COUNT || seen[i]) { ok = 0; break; }
		p = eq + 1;
		count = 0;
		hi = -1;
		for (; *p; p++)
		{
			if (space_char(*p)) continue;
			lo = nibble(*p);
			if (lo < 0) { ok = 0; break; }
			if (hi < 0) hi = lo;
			else
			{
				if (count >= fields[i].size) { ok = 0; break; }
				((unsigned char*)&keys)[fields[i].offset + count++] = (unsigned char)(hi * 16 + lo);
				hi = -1;
			}
		}
		if (!ok || hi >= 0 || count != fields[i].size) { ok = 0; break; }
		seen[i] = 1;
	}
	if (ferror(f)) ok = 0;
	if (fclose(f)) ok = 0;
	if (!ok)
	{
		fprintf(stderr, "Invalid input near line %lu (unknown/duplicate field, length, or hex).\n", number + (n == sizeof(line) - 1));
		return 0;
	}
	for (i = 0; i < FIELD_COUNT; i++)
	{
		if (!seen[i] && !(dvd_only && fields[i].optional))
		{
			fprintf(stderr, "Missing required field: %s\n", fields[i].name);
			return 0;
		}
	}
	return 1;
}

static int random_wrapper(void)
{
#ifdef _WIN32
	return BCryptGenRandom(NULL, wrapper, sizeof(wrapper), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
	FILE* f;
	int ok;
	f = fopen("/dev/urandom", "rb");
	if (!f) return 0;
	ok = fread(wrapper, 1, sizeof(wrapper), f) == sizeof(wrapper);
	if (fclose(f)) ok = 0;
	return ok;
#endif
}

static void encode(void)
{
	static const unsigned indexes[18] = {
		0x30, 0x48, 0x60, 0x34, 0x4c, 0x64, 0x38, 0x50, 0x68,
		0x3c, 0x54, 0x6c, 0x40, 0x58, 0x70, 0x44, 0x5c, 0x74
	};
	unsigned i, target;
	/* Encrypt in the final container slot: no intermediate block copy. */
	for (i = 0; i < 38; i++)
	{
		target = i < 18 ? indexes[i] * 2 : (i < 37 ? 0x220 + (i - 18) * 8 : 384);
		memcpy(store + target, (const unsigned char*)&keys + i * 8, 8);
		mg_3des_encrypt(wrapper, store + target);
	}
}

static int save_files(const char* directory)
{
	const unsigned char* data[3];
	static const unsigned sizes[] = { sizeof(store), sizeof(cards), sizeof(wrapper) };
	int fd[3], created, i, ok;
	size_t len;
	struct stat st;
	len = strlen(directory);
	if (stat(directory, &st) || !IS_DIRECTORY(st.st_mode))
	{
		fprintf(stderr, "Output directory must already exist.\n"); return 0;
	}
	for (i = 0; i < 3; i++)
	{
		if (len + 1 + strlen(names[i]) + 1 > sizeof(paths[i]))
		{ fprintf(stderr, "Output path too long.\n"); return 0; }
		memcpy(paths[i], directory, len);
		paths[i][len] = '/';
		strcpy(paths[i] + len + 1, names[i]);
	}
	data[0] = store; data[1] = cards; data[2] = wrapper;
	created = 0;
	ok = 1;
	/* Reserve every name exclusively before writing any payload. A failed
	 * reservation removes only files this invocation successfully created. */
	for (i = 0; i < 3; i++)
	{
		fd[i] = open(paths[i], CREATE_FLAGS, CREATE_MODE);
		if (fd[i] < 0) { ok = 0; break; }
		created++;
	}
	if (!ok) fprintf(stderr, "Cannot create %s (existing files are never overwritten).\n", names[i]);
	for (i = 0; i < created; i++)
	{
		if (ok && write(fd[i], data[i], sizes[i]) != (int)sizes[i]) ok = 0;
		if (close(fd[i])) ok = 0;
	}
	if (!ok)
	{
		for (i = 0; i < created; i++) unlink(paths[i]);
		fprintf(stderr, "Conversion not saved; check output directory permissions and space.\n");
	}
	return ok;
}

static void wipe(void* ptr, size_t size)
{
	volatile unsigned char* p;
	p = (volatile unsigned char*)ptr;
	while (size--) *p++ = 0;
}

int main(int argc, char** argv)
{
	size_t i;
	int dvd_only, arg, ok;
	if (argc == 2 && !strcmp(argv[1], "--template"))
	{
		puts("# Fill every field with hexadecimal bytes. Array slots are 0, 1, 2 in order.");
		for (i = 0; i < FIELD_COUNT; i++)
			printf("# %lu bytes%s\n%s=\n", (unsigned long)fields[i].size,
				fields[i].optional ? "; may be omitted with --dvd-only" : "", fields[i].name);
		return 0;
	}
	dvd_only = argc > 1 && !strcmp(argv[1], "--dvd-only");
	arg = dvd_only ? 2 : 1;
	if (argc != arg + 2)
	{
		fprintf(stderr, "Usage: mg-key-convert [--dvd-only] input.txt existing-output-directory\n"
			"       mg-key-convert --template\nNo keys or firmware are included. Retail only.\n");
		return 1;
	}
	if (sizeof(keys) != 304) return 1;
	ok = read_keys(argv[arg], dvd_only);
	if (ok && !random_wrapper()) { fprintf(stderr, "OS random generator failed.\n"); ok = 0; }
	if (ok) { encode(); ok = save_files(argv[arg + 1]); }
	wipe(&keys, sizeof(keys)); wipe(store, sizeof(store));
	wipe(cards, sizeof(cards)); wipe(wrapper, sizeof(wrapper));
	if (!ok) return 1;
	puts("Created the three retail keystore files. Key authenticity was not verified.");
	if (dvd_only) puts("DVD-only profile: keep separate from games/arcade. Console-bound KELFs may fail.");
	return 0;
}
