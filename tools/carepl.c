/* carepl: replays the commits of a CA_RAW capture (ca.bin and the ca-ool-<msg>-<desc>.bin files, written by the window server when CA_RAW=dir is in its environment file) through ca_scene.c without a
 * window server and prints the decode (CA_HOST_DEBUG=1: the layer records of every commit, CA_DEBUG=1: the large commits, the skipped animations, CA_DEBUG=2: every command) and the layers it made.
 * caoffline cannot do it for the large commits of a real Finder window (the key of their scene is the client's pid, which the message does not carry): every message goes to scene 1 here.
 *   carepl CADIR        (docs/development/FINDER-PIXEL-DIFF.md, "Stab": the window that lost its content after its first animation read 168 records, 509 after the fix) */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "ca_scene.h"
int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: carepl CADIR\n"); return 1; }
	char path[512]; snprintf(path, sizeof path, "%s/ca.bin", argv[1]);
	ca_set_dir(argv[1]);
	FILE *f = fopen(path, "rb"); if (!f) { fprintf(stderr, "carepl: cannot open %s\n", path); return 1; }
	fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
	uint8_t *d = malloc((size_t)sz); if (!d || fread(d, 1, (size_t)sz, f) != (size_t)sz) return 1;
	fclose(f); ca_reset();
	for (long p = 0; p + 4 <= sz;) { uint32_t n; memcpy(&n, d + p, 4); p += 4; if ((unsigned long)p + n > (unsigned long)sz) break; ca_feed_key(1, d + p, n); p += n; }
	fprintf(stderr, "carepl: %d layers, %d images, %d records resynchronised\n", ca_nlayers(), ca_nimages(), ca_resynced());
	return 0;
}
