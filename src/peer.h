/* Who is at the other end of a connection, and what program a process is: FreeBSD (the native window server) and Darwin (the Mach-O one) answer this differently. */
#ifndef WSD_PEER_H
#define WSD_PEER_H
#include <stddef.h>

int wsd_peer_pid(int fd);                              /* the process at the other end of a local socket, 0 when the system does not say */
int wsd_pid_path(int pid, char *path, size_t n);       /* the path of its executable: 0, or -1 */
int wsd_pid_name(int pid, char *name, size_t n);       /* the name of its executable, else the command name of the process: 0, or -1 */
#endif
