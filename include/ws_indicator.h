/* The privacy indicator: the dot that shows a camera (green) or a microphone (orange) is in use.  The window server draws it
 * itself, above everything, on every frame; no client can hide, move or cover it.  Only the camera daemon (a program with the
 * entitlement com.apple.private.camera or com.apple.private.microphone) may switch it on, and it lasts only as long as the
 * connection that asked: when the connection goes (the daemon exits or crashes) the dot goes with it.  See
 * docs/development/PRIVACY-INDICATOR.md. */
#ifndef WS_INDICATOR_H
#define WS_INDICATOR_H
#include <stdint.h>
#include <stddef.h>
#include "ws.h"

#define WS_IND_CAMERA 1
#define WS_IND_MIC    2

/* the private request (not Apple's: the id and layout of Apple's registration are not observed yet, see PRIVACY-INDICATOR.md):
 * size 0x28, kind u32@0x20 (WS_IND_*), on u32@0x24; reply retcode 0, 1010 (0x3f2) for a caller without the entitlement,
 * 1001 for a bad kind, MIG_BAD_ARGUMENTS for a bad size */
#define WS_MSG_PrivacyIndicator 59001

/* is the peer entitled for this kind: the entitlement is an attribute of its protected executable (SIP.md).  A function
 * pointer so that a test can answer; the default asks the system and answers "no" when it cannot find out (fail closed). */
extern int (*ws_ind_entitled)(int pid, int kind);

/* the request: owner = connection id, pid = the peer's process; returns the retcode */
int ws_ind_request(uint32_t owner, int pid, const uint8_t *buf, size_t len, uint32_t msgh_size);
void ws_ind_owner_cleanup(uint32_t owner);     /* the connection closed */
int ws_ind_mask(void);                         /* WS_IND_* bits that are on */
unsigned ws_ind_generation(void);              /* changes whenever the picture changes: the caller repaints the whole screen */
/* draws the dot (top right, beside the menu bar's status area) onto a rendered frame; scale = pixels per point */
void ws_ind_draw(ws_surface *dst, int scale);
#endif
