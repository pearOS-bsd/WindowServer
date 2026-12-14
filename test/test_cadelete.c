/* test_cadelete: the render server side of a context that is released, and of a client that is killed, against a running WindowServer (sh test/run_cadelete.sh).
 *
 * The test is carender-stub: it connects to the render socket ($WSD_CA_SOCKET) and sends what the stub sends, as records (u32 type, u32 length, payload):
 *   type 3  a commit with the pid of its sender in front (here: a context with a root layer and nothing else)
 *   type 4  CASDeleteClient: u32 pid, u32 context id (QuartzCore's CA::Context::destroy sends 0x9d0b when a CAContext is released)
 * A context that has a root and no window of the client is shown in a render window of its own, so the windows of the server (ws_win_list) tell what is alive.
 * Checks: a context makes one window and a delete takes it away; 500 contexts opened and closed one after the other (20 open at a time) leave 20 windows and the server does not grow;
 * 200 contexts open together (no limit); and a client that is killed with SIGKILL and not waited for (a zombie still passes kill(pid, 0): the e2e tests' ghost windows) loses every window within
 * three seconds.  The pid in the records is the child's: the scene of a client is keyed by it. */
#include "ws_client.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>

static int fail;
#define CHECK(c, ...) do { if (!(c)) { fail++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static int ca_connect(const char *path)
{
	struct sockaddr_un sa; int s = socket(AF_UNIX, SOCK_STREAM, 0);
	memset(&sa, 0, sizeof sa); sa.sun_family = AF_UNIX; strncpy(sa.sun_path, path, sizeof sa.sun_path - 1);
	if (s < 0 || connect(s, (struct sockaddr *)&sa, sizeof sa) < 0) { perror("connect to the render socket"); return -1; }
	return s;
}
static void send_rec(int s, uint32_t type, const void *a, uint32_t alen, const void *b, uint32_t blen)
{
	uint32_t h[2] = { type, alen + blen };
	if (write(s, h, 8) != 8 || (alen && write(s, a, alen) != (ssize_t)alen) || (blen && write(s, b, blen) != (ssize_t)blen)) { perror("write"); exit(2); }
}
/* a commit of context ctx: header, seed, context id, time stamp, "set root layer" (op 7), end */
static void commit(int s, uint32_t pid, uint32_t ctx)
{
	uint8_t m[0x1c + 16 + 1 + 8 + 1]; uint64_t root = ((uint64_t)ctx << 20) + 1; uint32_t id = 0x9c42;
	memset(m, 0, sizeof m);
	memcpy(m + 0x14, &id, 4); memcpy(m + 0x1c + 4, &ctx, 4);
	m[0x1c + 16] = 7; memcpy(m + 0x1c + 17, &root, 8);
	send_rec(s, 3, &pid, 4, m, sizeof m);
}
static void gone(int s, uint32_t pid, uint32_t ctx) { uint32_t r[2] = { pid, ctx }; send_rec(s, 4, r, 8, NULL, 0); }
static int nwins(ws_conn *c) { uint32_t ids[4096]; int total = 0; if (ws_win_list(c, 0, 0, ids, 4096, &total)) return -1; return total; }
/* wait until the number of windows is n (the server handles the records on its own time), at most `secs` seconds */
static int wait_wins(ws_conn *c, int n, int secs)
{
	for (int i = 0; i < secs * 20; i++) { if (nwins(c) == n) return 1; usleep(50000); }
	return nwins(c) == n;
}
static long rss_kb(void)
{
	const char *p = getenv("WSD_PID"); char cmd[64], line[64]; FILE *f; long v = 0;
	if (!p) return 0;
	snprintf(cmd, sizeof cmd, "ps -o rss= -p %s", p);
	if ((f = popen(cmd, "r")) == NULL) return 0;
	if (fgets(line, sizeof line, f)) v = atol(line);
	pclose(f);
	return v;
}

int main(void)
{
	const char *path = getenv("WSD_CA_SOCKET");
	ws_conn *c = ws_connect(NULL);
	int s; uint32_t pid = (uint32_t)getpid();

	if (!c || !path || (s = ca_connect(path)) < 0) { printf("test_cadelete: no server\n"); return 2; }
	int n0 = nwins(c);

	/* one context: one window, and the delete takes it */
	commit(s, pid, 10);
	CHECK(wait_wins(c, n0 + 1, 3), "a context with a root made %d windows (want %d)", nwins(c) - n0, 1);
	gone(s, pid, 10);
	CHECK(wait_wins(c, n0, 3), "after the delete %d windows are left (want %d)", nwins(c) - n0, 0);
	gone(s, pid, 10); gone(s, pid, 9999); gone(s, 1, 10);		/* a second delete, an unknown context and an unknown client are harmless */
	commit(s, pid, 11);
	CHECK(wait_wins(c, n0 + 1, 3), "the server still works after deletes of nothing");
	gone(s, pid, 11);
	CHECK(wait_wins(c, n0, 3), "and its window goes");

	/* 500 windows one after the other, 20 open at a time: nothing grows */
	long rss100 = 0;
	for (uint32_t i = 0; i < 500; i++) {
		commit(s, pid, 1000 + i);
		if (i >= 20) gone(s, pid, 1000 + i - 20);
		if (i % 50 == 49) usleep(100000);
		if (i == 100) rss100 = rss_kb();
	}
	CHECK(wait_wins(c, n0 + 20, 5), "500 contexts, 20 open: %d windows (want %d)", nwins(c) - n0, 20);
	long rss500 = rss_kb();
	if (rss100 && rss500) CHECK(rss500 - rss100 < 8192, "the server grew by %ld KB between context 100 and 500 (want under 8192)", rss500 - rss100);
	for (uint32_t i = 480; i < 500; i++) gone(s, pid, 1000 + i);
	CHECK(wait_wins(c, n0, 5), "all closed: %d windows left (want 0)", nwins(c) - n0);

	/* 200 contexts open together: there is no limit of 16 (or 96) */
	for (uint32_t i = 0; i < 200; i++) commit(s, pid, 5000 + i);
	CHECK(wait_wins(c, n0 + 200, 10), "200 contexts: %d windows (want 200)", nwins(c) - n0);
	for (uint32_t i = 0; i < 200; i++) gone(s, pid, 5000 + i);
	CHECK(wait_wins(c, n0, 10), "200 closed: %d windows left", nwins(c) - n0);

	/* a client that is killed: its windows go, though the process is a zombie (nobody waits for it) */
	pid_t kid = fork();
	if (kid == 0) { pause(); _exit(0); }
	for (uint32_t i = 0; i < 30; i++) commit(s, (uint32_t)kid, 7000 + i);
	CHECK(wait_wins(c, n0 + 30, 5), "the client has %d windows (want 30)", nwins(c) - n0);
	kill(kid, SIGKILL);
	usleep(200000);
	CHECK(kill(kid, 0) == 0, "the killed child is a zombie (the test needs one)");
#ifdef __APPLE__
	waitpid(kid, NULL, 0);		/* the server tells a zombie from a live process on FreeBSD only (pid_gone, SkyLight sls_carender.c): on macOS, where the tests also run, the child is reaped first */
#endif
	CHECK(wait_wins(c, n0, 4), "a killed client left %d windows", nwins(c) - n0);
#ifndef __APPLE__
	waitpid(kid, NULL, 0);
#endif

	if (fail) { printf("%d check(s) failed\n", fail); return 1; }
	printf("test_cadelete: ok\n");
	return 0;
}
