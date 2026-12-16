/* Synthetic converter output checked with the actual production decoder. */
#include <stdio.h>
#include <string.h>
#include "pcsx2/CDVD/MechaMg.h"

static int read_exact(const char* directory, const char* name, void* data, size_t size)
{
	char path[4096];
	FILE* f;
	int ok;
	if (strlen(directory) + strlen(name) + 2 > sizeof(path)) return 0;
	sprintf(path, "%s/%s", directory, name);
	f = fopen(path, "rb");
	if (!f) return 0;
	ok = fread(data, 1, size, f) == size && fgetc(f) == EOF;
	if (fclose(f)) ok = 0;
	return ok;
}

int main(int argc, char** argv)
{
	u8 enc[1024], cards[96], key[16], expected[304];
	MechaMgKeyStore decoded;
	FILE* f;
	int ok;
	if (argc != 3) return 1;
	if (!read_exact(argv[1], MECHA_MG_ENC_KEYSTORE_FILE, enc, sizeof(enc)) ||
		!read_exact(argv[1], MECHA_MG_CARD_KEYSTORE_FILE, cards, sizeof(cards)) ||
		!read_exact(argv[1], MECHA_MG_KEYSTORE_KEY_FILE, key, sizeof(key))) return 2;
	f = fopen(argv[2], "rb");
	if (!f) return 3;
	ok = fread(expected, 1, sizeof(expected), f) == sizeof(expected) && fgetc(f) == EOF;
	if (fclose(f)) ok = 0;
	if (!ok || sizeof(decoded) != sizeof(expected)) return 4;
	mecha_mg_decode_keystore(&decoded, enc, cards, key, MECHA_MG_MODE_RETAIL);
	return memcmp(&decoded, expected, sizeof(expected)) != 0;
}
