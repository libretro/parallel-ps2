/* SPDX-License-Identifier: LGPL-3.0+ */
/* Two pictures (PPM): how many of their bytes differ by more than `off`.
 *
 *   compare <a> <b> <off> <bytes>
 *
 * 0 if at most that many do; "5m" is five in a thousand. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char* read_ppm(const char* path, unsigned* w, unsigned* h)
{
	FILE* f = fopen(path, "rb");
	unsigned char* p;
	unsigned max;
	size_t n;
	if (!f || fscanf(f, "P6 %u %u %u", w, h, &max) != 3 || max != 255 || fgetc(f) == EOF || !*w || !*h
		|| *w > 16384 || *h > 16384)
	{
		printf("%s: not a picture\n", path);
		exit(2);
	}
	n = (size_t)*w * *h * 3;
	p = (unsigned char*)malloc(n);
	if (!p || fread(p, 1, n, f) != n)
	{
		printf("%s: cut short\n", path);
		exit(2);
	}
	fclose(f);
	return p;
}

int main(int argc, char** argv)
{
	unsigned aw, ah, bw, bh, off, most = 0;
	unsigned long n, i, differ = 0, over = 0, first = 0;
	double allowed;
	unsigned char *a, *b;
	if (argc != 5)
	{
		printf("usage: compare <a> <b> <off> <bytes>\n");
		return 2;
	}
	a       = read_ppm(argv[1], &aw, &ah);
	b       = read_ppm(argv[2], &bw, &bh);
	off     = (unsigned)atoi(argv[3]);
	allowed = atof(argv[4]);
	if (aw != bw || ah != bh)
	{
		printf("%ux%u and %ux%u\n", aw, ah, bw, bh);
		return 1;
	}
	n = (unsigned long)aw * ah * 3;
	if (strchr(argv[4], 'm'))
		allowed = allowed * (double)n / 1000.0;
	for (i = 0; i < n; i++)
	{
		const unsigned d = a[i] > b[i] ? a[i] - b[i] : b[i] - a[i];
		differ += d != 0;
		if (d > off && !over++)
			first = i / 3;
		most = d > most ? d : most;
	}
	free(a);
	free(b);
	if (!differ)
		printf("the same\n");
	else
	{
		printf("%lu bytes of %lu differ, by %u at most", differ, n, most);
		if (over)
			printf("; %lu by more than %u, the first at %lu,%lu", over, off, first % aw, first / aw);
		printf("\n");
	}
	return (double)over > allowed;
}
