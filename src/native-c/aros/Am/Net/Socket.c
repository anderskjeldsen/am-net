/* Am.Net.Socket on AROS: the libc implementation, compiled against the
 * calling task's bsdsocket.library base (see aros/am_net_aros.h). Two calls
 * differ from libc:
 *
 *  - close(): the SDK does not route it to bsdsocket, so on a socket it would
 *    close the C library descriptor that happens to have the same number. It
 *    becomes CloseSocket(). unistd.h is included first so its own declaration
 *    of close() is not rewritten.
 *
 *  - captureMainSocketBase (#runOnStartup): libc's is empty. Here it tells
 *    am_net_aros.c which task is main, the one that keeps libnet's base. */
#include <aros/am_net_aros.h>
#include <unistd.h>
#define close(fd) am_net_closesocket(fd)
#define Am_Net_Socket_captureMainSocketBase_0 am_net_libc_captureMainSocketBase_unused

#include <libc/Am/Net/Socket.c>

#undef Am_Net_Socket_captureMainSocketBase_0
function_result Am_Net_Socket_captureMainSocketBase_0(void)
{
    function_result __result = { .has_return_value = false };
    am_net_aros_set_main_task();
    return __result;
}
