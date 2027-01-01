/* Internals of WindowServer shared with the protocol families (src/sls_*.c). */
#ifndef WSD_PRIV_H
#define WSD_PRIV_H
#include "ws.h"
#include "ws_ipc.h"
#include "sls_wire.h"
#include <stdint.h>
#include <stddef.h>

/* replies leave through wsd_send, which zeroes the NDR record of the success replies the real server leaves zeroed (see sls_zero_ndr.h) */
int wsd_send(int sock, const struct iovec *iov, int iovcnt, const int *fds, int nfds);
#define ws_ipc_send wsd_send

#include <sys/types.h>
typedef struct {
	int fd; uint32_t id; int efd; int pid; int cpid;       /* cpid: the process of the client when a front brings it (the hello of wsbridge) */ char app[64]; int handshaken; uid_t uid;       /* the account the client runs as (getpeereid) */
	uint32_t notify_n, notify[256];                                           /* connection notification interests */
	uint32_t pnotify_n, pnotify[64];                                          /* the process notification interests (SetProcessNotifyInterests), kept in notify[] across SetConnectionNotifyInterests */
	int registered; uint32_t psn_hi, psn_lo, session_id; int app_type;          /* process record made by CreateApplication */
	uint32_t key_override;                                                       /* OverrideKeyRegistration bits (one per special key 0..6) */
	int dock;                                                                    /* 0 not checked, 1 this connection is the Dock, -1 it is not */
	uint64_t gesture_mask; uint32_t coalesce_mask, notes;                        /* SetGestureEventSubmask, CoalesceEventsInMask, SetNotifications */
	uint8_t *dgq; size_t dgn, dgcap; int dg_wake; int mach; int first_stream; int vis_sent; uint32_t vis_wids[16];                                 /* the datagrams for the client (the real SkyLight pulls them with GetPortStreamOutofline), and whether the client was woken for them */
} conn;
void wsd_note_mach(conn *c, uint32_t type, const void *data, uint32_t n);	/* a SkyLight notification for a Mach client that asked for the type */
void wsd_window_visible_pid(int pid, uint32_t wid);
void wsd_window_visible(conn *c, uint32_t wid);	/* a window of the client was ordered in: 906, 904, 912 */
void wsd_datagram_push(conn *c, uint32_t kind, const void *payload, uint32_t n);	/* a record [kind u32][length u32][payload, padded to 4] for the client, and a wake message on its event channel */

extern ws_server *srv;
extern int wsd_dirty;                                   /* set when something visible may have changed */
conn *wsd_conn_by_id(uint32_t id);
conn *wsd_conn_by_client_pid(int pid);
/* the process that a connection belongs to: a program of the Mac reaches the server through wsbridge, so the peer of its socket is wsbridge and the program is the pid of its hello (cpid).  Every pid told to a client is this one. */
static inline int wsd_conn_pid(const conn *c) { return c->cpid ? c->cpid : c->pid; }
int wsd_window_state_shm(uint32_t wid);
void wsd_window_state_moved(uint32_t wid);
void wsd_window_state_sync(void);
void sls_scoreboard_set_cursor(int x, int y);                                  /* the cursor position in the event scoreboard (GetEventShmem) */                                                 /* the memory of a window for a client of the Mac (its state, written by the server): a descriptor, -1 on failure */
void sls_scoreboard_set_input(int buttons, uint32_t flags);                      /* the pointer buttons and the modifier flags in the event scoreboard (CGEventSourceButtonState / FlagsState of source 0) */
ws_surface *sls_render_backing(uint32_t wid);                                  /* the pixels of a client window (the backing of its render window), NULL if none */
void sls_window_set_title(uint32_t wid, const char *title);                    /* kCGSWindowTitle of a window of the window server (its kCGWindowName) */                                         /* the main connection of a client process, NULL if none */
int sls_set_origin_relative(conn *c, uint32_t wid, uint32_t rel, double dx, double dy, int movement_parent);   /* SetWindowOriginRelativeToWindow (message 30186 and transaction operation 65): 0, or 1000 when a window is unknown or lacks rights */
int sls_transaction_apply(conn *c, const uint8_t *ops, size_t n);              /* runs an encoded operation stream (a CA-fenced transaction) for the connection: 0, or 1001 */
int sls_updates_hold(uint32_t owner, uint32_t wid, const ws_rect *r);       /* UI updates disabled for the connection: 1 = the flush was kept until they are enabled again */
int sls_updates_disabled(uint32_t owner);
int wsd_conns_for_pid(int pid, uint32_t *ids, int max);                           /* the live connections of a process */
int wsd_conn_ids_of_pid(int pid, uint32_t *ids, int max);                          /* the ids of every connection of a process */
conn *wsd_conn_by_psn(uint32_t hi, uint32_t lo);                                    /* the connection that registered this process (CreateApplication), NULL if none */

/* replies: 0x24 simple, 0x28 with one value, MIG error, header for custom layouts */
void wsd_session_state(uid_t *uid, int *on_console, int *login_done);	/* wsd.c */
void fill_reply_header(mach_msg_header_t *r, const mach_msg_header_t *req, uint32_t size, int complex);
int reply_simple(int fd, const mach_msg_header_t *req, int32_t retcode);
int reply_value(int fd, const mach_msg_header_t *req, int32_t value);
int reply_mig_error(int fd, const mach_msg_header_t *req, int32_t code);
int simple_ok(const mach_msg_header_t *h, size_t len, size_t want);   /* not complex, size and datagram length both equal want */
/* VNC (src/vnc.c) */
struct ws_input_s;
int wsd_vnc_listen(int port, const char *password);                          /* the listening descriptor (127.0.0.1), -1 on failure */
int wsd_vnc_accept(void);                                                    /* the viewer's descriptor to watch, -1 if refused */
int wsd_vnc_client_fd(void);
int wsd_vnc_connected(void);
int wsd_vnc_flush(void);                                                    /* push queued update bytes; 1 = more waits for the socket, -1 = error */
int wsd_vnc_backlog(void);
int wsd_vnc_wants(uint64_t key);                                             /* 1 when the viewer waits for an update and something changed */
int wsd_vnc_update(const ws_surface *screen, uint64_t key);
int wsd_vnc_des_response(const char *password, const uint8_t challenge[16], uint8_t out[16]);
int wsd_sandbox_enter(int listen_fd, int kq);                                 /* Capsicum capability mode (FreeBSD); -1 elsewhere */
int holds_rights(const conn *c, uint32_t wid);
uint32_t wsd_rights_held(const conn *c, uint32_t wid);                       /* the rights mask the connection holds on the window (owner: 0x30007) */
int wsd_grant_create(conn *c, uint32_t recip, uint32_t wid, uint32_t a, uint32_t b);
int wsd_grant_complete(conn *c, uint32_t wid, uint32_t id);
uint32_t wsd_grant_id(uint32_t wid);
int wsd_rights_relinquish(conn *c, uint32_t wid, uint32_t mask);
int wsd_window_surfaces(uint32_t wid, uint32_t *out, int max);          /* surface ids of a window; returns the count */

int wsd_bind_surface(conn *c, uint32_t wid, uint32_t sid, int kind, uint32_t a, uint32_t b);   /* BindSurface semantics, returns the retcode */
extern int wsd_screen_w, wsd_screen_h;
int wsd_capture_shm(int x, int y, int w, int h, int with_cursor);      /* the composed screen as shared memory (BGRA), -1 on failure */
int sls_hotkey_match(int keycode, uint32_t flags, uint32_t *owner, uint64_t *id);   /* 1: a registered hot key */
int sls_symbolic_hotkey(uint32_t id, uint16_t *key, uint16_t *mods, uint32_t *flags, int *enabled);   /* the session's symbolic hot key table: 0 valid, 1 unset, -1 bad id */
uint64_t sls_space_of_window(uint32_t wid);                       /* the space a window is in (1: the default space) */
int ool_request(const mach_msg_header_t *h, const uint8_t *buf, size_t len, uint32_t want_size, int *err);   /* a complex request with one OOL descriptor: its size, or -1 with *err */
int wsd_remove_surface(conn *c, uint32_t wid, uint32_t sid);
int wsd_remove_all_surfaces(conn *c, uint32_t wid);                             /* RemoveAllSurfaces: the retcode */

/* Protocol families. Each returns -2 for an id it does not handle, otherwise the result of sending the reply (>= 0) or -1 to drop the connection. */
int sls_ext_dispatch(conn *c, const uint8_t *buf, size_t len);
void sls_ext_owner_cleanup(uint32_t owner);

#define MIG_SIZE_ERR  (-304)                            /* wrong request size: MIG_BAD_ARGUMENTS */
#define MIG_TYPE_ERR  (-300)

/* little-endian field access in a request/reply buffer */
static inline uint32_t rd32(const uint8_t *b, size_t off) { uint32_t v; __builtin_memcpy(&v, b + off, 4); return v; }
static inline void wr32(uint8_t *b, size_t off, uint32_t v) { __builtin_memcpy(b + off, &v, 4); }
/* hid_input.c: the IOHIDEvent behind the events being dispatched */
void wsd_set_hid_event(const void *data, size_t n);
#endif

#define WSD_NOTE_TAP_DATA 0x54415044u          /* notification type that carries event tap data to the tapping connection ("TAPD") */
void sls_tap_deliver(int cgtype, const uint8_t *rec, size_t n);
int sls_tap_filter_key(int key, int down);                                  /* 1 when an active tap holds the key event */
void sls_tap_post_result(uint32_t tap_id, uint32_t seq, const uint8_t *data, size_t n);
int sls_transition_poll(void);                                                 /* ends the due transitions; ms until the next one, -1 when none */
int sls_tap_poll(void);                                                      /* ms until a held event times out, -1 when none */
/* remote views (wsd.c keeps what the owners were told; src/sls_carender.c looks at the screen) */
void wsd_remote_views_begin(void);
void wsd_remote_view_state(uint32_t owner, uint32_t ctx, int shown, int unobscured, int trusted);
void wsd_remote_views_end(void);
int wsd_remote_view_token_valid(uint32_t ctx, uint64_t token);
struct ws_server;
void sls_remote_views_check(ws_server *srv);
int wsd_may_trust_for_obscuring(conn *c);
/* CoreAnimation render server (src/sls_carender.c) */
int wsd_ca_listen(const char *path);                                         /* the listening descriptor, -1 on failure */
int wsd_ca_accept(int ls);                                                   /* the descriptor of a new client to watch, -1 if none */
int wsd_ca_client(int fd);
struct ws_server;
int wsd_ca_read(int fd, ws_server *srv, int sw, int sh);                     /* -1: the client went away */
int wsd_pid_gone(int pid);                                                     /* the process is gone, or killed and not waited for yet (a zombie passes kill(pid, 0)) */
void wsd_ca_client_closed(ws_server *srv, int pid);                          /* the connection of a client closed: when its process is gone too, its render windows and layers go at once */
int wsd_ca_reap(ws_server *srv);                                               /* drops the render windows of clients whose process is gone (about once a second) */
void wsd_bind_layer_ctx(uint32_t wid, uint32_t ctx);                          /* src/sls_window.c: bind a CA context to a window (CreateWindow carries the context id) */
uint32_t wsd_layer_ctx_window(uint32_t ctx);                                  /* src/sls_window.c: the window bound to a CA context, 0 if none */
