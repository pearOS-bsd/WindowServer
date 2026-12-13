/* Windows of a program of the Mac are released.  The Mac's SkyLight sends TerminateWindow from _CGSWindowFinalize only when the connection id in the CreateWindow reply (+0x34) is one of
 * the process's own (CGSCurrentProcessOwnsConnectionID), and takes the port from the int at 0x98 of the window's shared state (decompiled, macOS 26.7.2).  This client follows the same rule:
 * open and close many windows and count the server's windows of the connection.   sh test/run_one.sh test_window_release */
#include "ws_client.h"
#include "ws_ipc.h"
#include "ws_region.h"
#include "sls_wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>

#define CYCLES 100
static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static void hdr(mach_msg_header_t *h, uint32_t size, int id, int complex)
{
	h->msgh_bits = (complex ? MACH_MSGH_BITS_COMPLEX : 0) | MACH_MSGH_BITS(MACH_MSG_TYPE_COPY_SEND, MACH_MSG_TYPE_MAKE_SEND_ONCE);
	h->msgh_size = size; h->msgh_remote_port = 1; h->msgh_local_port = 1; h->msgh_voucher_port = 0; h->msgh_id = id;
}

/* the handshake of a program of the Mac: the event channel comes with the request (wsbridge brings it); returns the connection id */
static uint32_t handshake(int s, int evfd)
{
	const char *app = "window-release";
	uint32_t n = (uint32_t)strlen(app) + 1, size = ((n + 3) & ~3u) + 0x54;
	uint8_t req[0x454]; memset(req, 0, sizeof req);
	sls_new_connection_head hd; memset(&hd, 0, sizeof hd);
	{ mach_msg_header_t h; hdr(&h, size, SLS_MSG_NewConnectionPort, 1); memcpy(&hd.h, &h, sizeof h); }
	hd.body.msgh_descriptor_count = 2;
	hd.port_a = (mach_msg_port_descriptor_t){ .disposition = MACH_MSG_TYPE_MOVE_SEND, .type = MACH_MSG_PORT_DESCRIPTOR };
	hd.port_b = hd.port_a; hd.ndr = WS_NDR; hd.name_len = n;
	memcpy(req, &hd, sizeof hd); memcpy(req + sizeof hd, app, n);
	struct iovec v = { req, size };
	sls_new_connection_rep rep; int fds[WS_IPC_MAX_FDS], nfds = 0;
	if (ws_ipc_send(s, &v, 1, &evfd, 1) || ws_ipc_recv(s, &rep, sizeof rep, fds, &nfds) != (ssize_t)sizeof rep) return 0;
	for (int i = 0; i < nfds; i++) close(fds[i]);
	return rep.connection_id;
}

/* CreateWindow: the window id, the owner the reply names and the owner the shared state names */
static uint32_t create(int s, uint32_t *owner, uint32_t *state_owner)
{
	ws_rect f = { 10, 10, 40, 30 };
	uint8_t region[64];
	size_t rl = ws_region_serialize(&f, 1, region, sizeof region);
	sls_create_window_req q; memset(&q, 0, sizeof q);
	{ mach_msg_header_t h; hdr(&h, sizeof q, SLS_MSG_CreateWindow, 1); memcpy(&q.h, &h, sizeof h); }
	q.body.msgh_descriptor_count = 1;
	q.region = (mach_msg_ool_descriptor_t){ .deallocate = 1, .copy = 1, .type = MACH_MSG_OOL_DESCRIPTOR, .size = (uint32_t)rl };
	q.ndr = WS_NDR; q.window_type = 2; q.region_size = (uint32_t)rl;
	struct iovec v[2] = { { &q, sizeof q }, { region, rl } };
	sls_create_window_rep r; int fds[WS_IPC_MAX_FDS], nfds = 0;
	*owner = *state_owner = 0;
	if (ws_ipc_send(s, v, 2, NULL, 0) || ws_ipc_recv(s, &r, sizeof r, fds, &nfds) != (ssize_t)sizeof r || nfds != 1) return 0;
	*owner = r.out34;
	uint8_t *m = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fds[0], 0);
	if (m != MAP_FAILED) { memcpy(state_owner, m + 0x98, 4); munmap(m, 4096); }
	close(fds[0]);
	return r.window_id;
}

static int count(ws_conn *c, uint32_t owner)
{
	uint32_t ids[1024]; int total = -1;
	return ws_win_list(c, (int)owner, 0, ids, 1024, &total) ? -1 : total;
}

int main(void)
{
	int s = ws_ipc_connect(getenv("WS_SOCKET")), ev[2];
	ws_conn *watch = ws_connect(NULL);
	if (s < 0 || !watch || socketpair(AF_UNIX, SOCK_DGRAM, 0, ev)) { printf("cannot connect\n"); return 1; }
	uint32_t cid = handshake(s, ev[1]);
	CHECK(cid != 0);
	int before = count(watch, cid), sent = 0;
	CHECK(before == 0);
	for (int i = 0; i < CYCLES; i++) {
		uint32_t owner, state_owner, wid = create(s, &owner, &state_owner);
		CHECK(wid && owner == cid && state_owner == cid);
		if (!wid) break;
		if (owner != cid || state_owner != cid) continue;		/* what SkyLight does with a window it does not own: nothing */
		sls_terminate_req t; memset(&t, 0, sizeof t); hdr((mach_msg_header_t *)&t, sizeof t, SLS_MSG_TerminateWindow, 0);
		{ NDR_record_t n = WS_NDR; memcpy((uint8_t *)&t + 0x18, &n, 8); memcpy((uint8_t *)&t + 0x20, &wid, 4); }
		struct iovec v = { &t, sizeof t }; sls_simple_reply rep; int fds[WS_IPC_MAX_FDS], nfds = 0;
		if (ws_ipc_send(s, &v, 1, NULL, 0) == 0 && ws_ipc_recv(s, &rep, sizeof rep, fds, &nfds) == (ssize_t)sizeof rep && rep.retcode == 0) sent++;
		if (fails > 3) break;
	}
	int after = count(watch, cid);
	CHECK(sent == CYCLES);
	CHECK(after == before);
	printf("test_window_release: %d cycles, %d released, windows %d -> %d: %s\n", CYCLES, sent, before, after, fails ? "FAIL" : "ok");
	ws_disconnect(watch);
	return fails != 0;
}
