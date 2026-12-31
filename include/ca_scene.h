/* ca_scene: decoder + painter of the CoreAnimation commit stream of the render server protocol (messages 0x9c42..0x9c45).
 * One scene per process for now.  Out-of-line data (Image pixels) is read from <dir>/ca-ool-<n>-<k>.bin, where n numbers the complex messages and k is the descriptor. */
#ifndef CA_SCENE_H
#define CA_SCENE_H
#include <stdint.h>
#include <stddef.h>
typedef uint8_t *(*ca_ool_fn)(void *ctx, int msg, int desc, size_t *size);	/* the out-of-line data of descriptor desc of the msg-th complex message: malloc'd, or NULL */
typedef int (*ca_chameleon_fn)(float rgb[3]);	/* the colour of the chameleon (the window server's tint of the desktop picture, 0..1 per channel): 1 when there is one */
void ca_set_chameleon_source(ca_chameleon_fn fn);	/* a CAChameleonLayer paints this colour at its opacity (none: nothing, as the Mac's render server does without a chameleon colour); asked at every root painted */
void ca_set_dir(const char *dir);
void ca_set_ool_loader(ca_ool_fn fn, void *ctx);	/* default: files in the directory */
void ca_reset(void);
void ca_set_msg_number(int n);	/* the number of the next complex commit (the key of its out-of-line data), when the sender numbers them */
int ca_feed(const uint8_t *msg, size_t n);		/* one commit message (as the render server received it, from the header on); returns the scene (one for each context) it went to, -1 if not understood */
int ca_feed_key(uint32_t key, const uint8_t *msg, size_t n);
/* the payload of a context (command 8 of a commit: -[CAContext setPayload:], a CF dictionary).  SkyLight puts its CA-fenced transactions there
 * (sls_transaction_commit_ca of SkyLight 26.7.2: { SLSTxn: the encoded operations, SLSTxnID, SLSSID }); the handler gets the bytes of SLSTxn
 * with the key of the scene (the client's pid for the commits of carender-stub) and the context id */
typedef void (*ca_payload_fn)(uint32_t key, uint32_t ctx, const uint8_t *txn, size_t n);
void ca_set_payload_handler(ca_payload_fn fn);
void ca_scene_drop(int i);		/* the client of scene i is gone: its layers and images are freed, the slot is reused */	/* the same, with the key of the scene given (the pid of the client) */
typedef struct { int x, y, w, h, radius, mode; const float (*p)[4]; const unsigned char *set; float src_blur; int nfill; float fill[4][24]; uint64_t backdrop_id; int nel; int el[8][5]; float smooth; uint64_t sdf; } ca_glass;	/* nel >= 2: the elements of one CASDFLayer (x, y, w, h, radius in the coordinates of x, y) melted with its smoothness into one shape (QuartzCore's SDFElementGroupNode); sdf: that layer */	/* p / set: the glassBackground filter's keys (0x14d + i) of the backdrop that lies under the shape, NULL if none */	/* a glass shape: a rounded rectangle in the window (top left origin), mode 1 regular */
int ca_scene_glass(int scene, int root, int height, ca_glass *out, int max);	/* the CASDFElementLayers of a root, for the glass of its window */
int ca_nscenes(void);
int ca_scene_root_geom(int scene, int root, double *x, double *y, double *w, double *h);	/* position / size of the root layer */
int ca_scene_root_take_dirty(int scene, int i);	/* 1 when the root's context committed since the last call (clears it) */
void ca_scene_root_mark_dirty(int scene, int i);
void ca_scene_dirty_all(int scene);		/* every root of the scene must be painted again */
int ca_scene_nroots(int scene);			/* the render contexts of a scene that have a root layer */
int ca_scene_nlive_roots(int scene);		/* the roots that are in use (a context that is gone leaves a free slot in the table: ca_scene_nroots is its length) */
int ca_scene_root_used(int scene, int i);
int ca_scene_context_release(uint32_t key, uint32_t ctx, int *root);	/* CASDeleteClient: the context of the client key is gone: its layers, images, image queues and root are freed; returns the scene (-1 none) and the root slot it had (-1 none) */
uint32_t ca_scene_root_ctx(int scene, int i);
int ca_ctx_hosted(uint32_t ctx);
int ca_scene_hosts(int scene);	/* 1 when a layer of the scene is a CALayerHost: it is painted again whenever another scene changes */	/* 1 when a CALayerHost of some scene shows the context: it is drawn there, not in a window of its own */	/* the context id of the i-th root */
void ca_paint_root(int scene, int i, uint8_t *bgra, int w, int h, int stride);
typedef struct { uint32_t ctx; int x, y, w, h, covered, faded; } ca_host;	/* covered: the tree draws over the hosted picture, or clips it; faded: it is drawn with less than full opacity */	/* a CALayerHost that the last ca_paint_root drew: the hosted render context and where its root layer is (canvas pixels, top-left origin) */
int ca_painted_hosts(ca_host *out, int max);
int ca_paint_root_split(int scene, int i, uint8_t *bgra, int w, int h, int stride, uint8_t *under, int ustride);	/* the same, and what is painted before the first glass backdrop (a glassBackground CABackdropLayer) goes to under instead: 1 when there was one */	/* the tree of one context on a transparent canvas */
uint32_t ca_scene_ctx(int scene);
void ca_scene_info(int scene, int *nlayers, int *nimages);
void ca_paint_scene(int scene, uint8_t *bgra, int w, int h, int stride);	/* one scene on a transparent canvas (premultiplied BGRA) */
int ca_load_file(const char *path);		/* the whole stream (u32 length + message, repeated): rebuilds the scene; 0 on success */
void ca_paint(uint8_t *bgra, int w, int h, int stride);
int ca_nlayers(void);
int ca_nimages(void);
int ca_resynced(void);
/* image queues (CAImageQueue: CAMetalLayer ...): the render server names the shared memory of a queue that a layer shows (the msg-th message's descriptor desc, capacity slots) to the side that has it mapped,
 * which then reports the newest image of the queue: ca_queue_frame with its IOSurface id (mapped through /dev/iosurface); returns the scene to repaint or -1 */
typedef void (*ca_watch_fn)(int msg, int desc, int capacity, int port_desc);	/* port_desc: the descriptor of the queue's client port (-1: none) */
void ca_set_queue_watcher(ca_watch_fn fn);
int ca_queue_frame(int msg, int desc, uint32_t surface);
#endif
