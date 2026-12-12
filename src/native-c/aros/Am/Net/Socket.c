/* Am.Net.Socket on AROS: the libc implementation, compiled against the
 * calling task's bsdsocket.library base (see aros/am_net_aros.h). Two calls
 * differ from libc:
 *
 *  - close(): the SDK does not route it to bsdsocket, so on a socket it would
 *    close the C library descriptor that happens to have the same number. It
 *    becomes CloseSocket(). unistd.h is included first so its own declaration
 *    of close() is not rewritten.
 *
 *  - releaseNative/obtainNative: a descriptor belongs to the bsdsocket base of
 *    the task that made it, so handing a socket to another task is
 *    ReleaseSocket() here and ObtainSocket() there, as on AmigaOS.
 *
 *  - captureMainSocketBase (#runOnStartup): libc's is empty. Here it tells
 *    am_net_aros.c which task is main, the one that keeps libnet's base. */
#include <aros/am_net_aros.h>
#include <unistd.h>
#define close(fd) am_net_closesocket(fd)
#define Am_Net_Socket_captureMainSocketBase_0 am_net_libc_captureMainSocketBase_unused
#define Am_Net_Socket_releaseNative_0 am_net_libc_releaseNative_unused
#define Am_Net_Socket_obtainNative_0 am_net_libc_obtainNative_unused

#include <libc/Am/Net/Socket.c>

#undef Am_Net_Socket_captureMainSocketBase_0
#undef Am_Net_Socket_releaseNative_0
#undef Am_Net_Socket_obtainNative_0
function_result Am_Net_Socket_captureMainSocketBase_0(void)
{
    function_result __result = { .has_return_value = false };
    am_net_aros_set_main_task();
    return __result;
}

// release/obtain on AROSTCP: ReleaseSocket() parks the socket in the stack under
// a unique id on the calling task's base, and ObtainSocket() on another task's
// base takes it from there.
#ifndef UNIQUE_ID
#define UNIQUE_ID (-1)
#endif
function_result Am_Net_Socket_releaseNative_0(aobject * const this)
{
    function_result __result = { .has_return_value = true };
    bool __returning = false;
    int s = this->object_properties.class_object_properties.object_data.value.int_value;
    LONG id;
    if (s < 0) {
        __throw_simple_exception("Socket not created", "in Am_Net_Socket_releaseNative_0", &__result);
        goto __exit;
    }
    id = ReleaseSocket(s, UNIQUE_ID);
    if (id < 0) {
        __throw_simple_exception("ReleaseSocket failed", "in Am_Net_Socket_releaseNative_0", &__result);
        goto __exit;
    }
    am_net_unregister_fd(s);
    this->object_properties.class_object_properties.object_data.value.int_value = -1;
    __result.return_value.value.int_value = (int) id;
    __result.return_value.flags = PRIMITIVE_INT;
__exit: ;
    return __result;
}

function_result Am_Net_Socket_obtainNative_0(aobject * const this, int id)
{
    function_result __result = { .has_return_value = false };
    bool __returning = false;
    LONG s;
    s = ObtainSocket(id, AF_INET, SOCK_STREAM, 0);
    if (s < 0) {
        __throw_simple_exception("ObtainSocket failed: no socket with that id", "in Am_Net_Socket_obtainNative_0", &__result);
        goto __exit;
    }
    this->object_properties.class_object_properties.object_data.value.int_value = (int) s;
    am_net_register_fd((int) s);
__exit: ;
    return __result;
}
