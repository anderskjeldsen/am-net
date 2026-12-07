#pragma once
/*
 * bsdsocket.library on AROS, one library base per task.
 *
 * AROSTCP gives every OpenLibrary("bsdsocket.library") its own base, and a
 * base only works in the task that opened it: from any other task socket()
 * fails (Am.Net reported "Unable to create socket"). Descriptors are per base
 * too, so a socket belongs to the task that created it.
 *
 * The SDK's <defines/bsdsocket.h> turns socket(), connect(), send(), ... into
 * LVO calls through the identifier SocketBase. Defining SocketBase as a call
 * that returns the CALLING task's base makes every such call site per-task
 * without touching it: the main task gets the base libnet's autoinit opened,
 * any other task opens its own on first use (see am_net_aros.c).
 *
 * The AmigaOS port instead swaps the global SocketBase from a tc_Launch
 * handler. That cannot work here: the AROS PC kernel never calls tc_Launch.
 *
 * Include this BEFORE any socket header, in every AROS C file that makes
 * socket calls. Code compiled without it (the SDK's libnet select() and
 * OpenSSL's socket BIO) still reads the global, which is only right on the
 * main task. am_net_select() below replaces the first; am-ssl's AROS natives
 * give OpenSSL a BIO of their own instead of SSL_set_fd().
 */
#include <exec/types.h>
#include <exec/libraries.h>

struct Library *am_net_aros_socket_base(void);

/* Called on the main task at startup (Socket's #runOnStartup hook): the main
 * task keeps the base libnet's autoinit opened for it. */
void am_net_aros_set_main_task(void);

#ifndef AM_NET_AROS_IMPL
#define SocketBase (am_net_aros_socket_base())
#endif

#include <proto/exec.h>
#include <proto/bsdsocket.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netdb.h>

#ifndef FIONBIO
#define FIONBIO _IOW('f', 126, long)
#endif

/* POSIX calls that the SDK leaves to the C library, which has its own
 * descriptor numbers: close() or fcntl() on a socket number would act on an
 * unrelated file (socket 0 is stdin's number). */
static inline int am_net_closesocket(int fd)
{
    return (int) CloseSocket(fd);
}

static inline int am_net_set_nonblocking(int fd, int enabled)
{
    long on = enabled ? 1 : 0;
    return (int) IoctlSocket(fd, FIONBIO, (char *) &on);
}

/* select() for socket descriptors, on the calling task's base. The SDK's
 * libnet select() reads the global SocketBase. */
static inline int am_net_select(int nfds, fd_set *r, fd_set *w, fd_set *e, struct timeval *tv)
{
    return (int) WaitSelect(nfds, r, w, e, (APTR) tv, NULL);
}

