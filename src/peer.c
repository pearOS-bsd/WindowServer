/* See peer.h. */
#include "peer.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#ifdef __FreeBSD__
#include <sys/param.h>
#include <sys/ucred.h>
#include <sys/un.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#elif defined(__APPLE__)
#include <sys/un.h>
#include <libproc.h>
#endif

int wsd_peer_pid(int fd)
{
#if defined(__APPLE__)
	int pid = 0; socklen_t l = sizeof pid;
	return getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &l) == 0 ? pid : 0;
#elif defined(__FreeBSD__)
	struct xucred xu; socklen_t l = sizeof xu;
	return getsockopt(fd, 0 /* SOL_LOCAL */, LOCAL_PEERCRED, &xu, &l) == 0 ? xu.cr_pid : 0;
#else
	(void)fd; return 0;
#endif
}

int wsd_pid_path(int pid, char *path, size_t n)
{
	if (pid <= 0 || !n) return -1;
#ifdef __FreeBSD__
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PATHNAME, pid }; size_t len = n;
	return sysctl(mib, 4, path, &len, NULL, 0) == 0 && path[0] ? 0 : -1;
#elif defined(__APPLE__)
	char p[PROC_PIDPATHINFO_MAXSIZE];
	if (proc_pidpath(pid, p, sizeof p) <= 0) return -1;
	return snprintf(path, n, "%s", p) < (int)n ? 0 : -1;
#else
	(void)path; return -1;
#endif
}

int wsd_pid_name(int pid, char *name, size_t n)
{
	char path[1024];
	if (pid <= 0 || !n) return -1;
	if (wsd_pid_path(pid, path, sizeof path) == 0) { const char *b = strrchr(path, '/'); snprintf(name, n, "%s", b ? b + 1 : path); return 0; }
	/* a program of the Mac (run by darwinator) has no path for the FreeBSD kernel (KERN_PROC_PATHNAME: ENOENT, seen with dtrace on the GPU VM): the command name of its process is its executable's name */
#ifdef __FreeBSD__
	struct kinfo_proc kp; size_t len = sizeof kp; int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, pid };
	if (sysctl(mib, 4, &kp, &len, NULL, 0) != 0 || len < sizeof kp) return -1;
	snprintf(name, n, "%s", kp.ki_comm); return 0;
#elif defined(__APPLE__)
	char comm[64];
	if (proc_name(pid, comm, sizeof comm) <= 0) return -1;
	snprintf(name, n, "%s", comm); return 0;
#else
	return -1;
#endif
}
