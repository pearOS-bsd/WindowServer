/* wshit x y [x2 y2 step]: the window FindWindow (30014) returns at a point, or at every point of a grid (the hit test of the pointer: where a click goes) */
#include <stdio.h>
#include <stdlib.h>
#include "ws_client.h"
int main(int argc, char **argv)
{
	ws_conn *c = ws_connect(NULL);
	if (!c || argc < 3) { fprintf(stderr, "usage: wshit x y [x2 y2 step]\n"); return 1; }
	int x = atoi(argv[1]), y = atoi(argv[2]);
	if (argc < 6) { printf("%u\n", (unsigned)ws_win_find(c, x, y)); return 0; }
	int x2 = atoi(argv[3]), y2 = atoi(argv[4]), st = atoi(argv[5]); if (st < 1) st = 1;
	for (int yy = y; yy <= y2; yy += st) { printf("%4d:", yy); for (int xx = x; xx <= x2; xx += st) printf(" %u", (unsigned)ws_win_find(c, xx, yy)); printf("\n"); }
	return 0;
}
