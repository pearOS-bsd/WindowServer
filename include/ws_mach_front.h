/* The Mach services of a WindowServer that is a Mac program (src/mach_front.c; Darwin only). */
#ifndef WS_MACH_FRONT_H
#define WS_MACH_FRONT_H
#define WS_MACH_MARKER "/var/run/WindowServer.mach"	/* the pid of the server that registers the Mac's services itself */
/* starts the threads that serve com.apple.windowserver.active and hand the requests to the server listening at path; 0, or -1 */
int ws_mach_front_start(const char *path);
#ifdef WS_MACH_SERVICES
extern unsigned long long ws_mach_cookie;		/* in the hello of the server's own connections: only with it does a connection speak for another process */
#else
#define ws_mach_cookie 0ull
#endif
#endif
