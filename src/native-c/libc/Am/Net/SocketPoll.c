/* Readiness for many sockets at once. See Am/Net/SocketPoll.aml.
 *
 * Plain POSIX: select(), fcntl(O_NONBLOCK), connect() with EINPROGRESS.
 * Nothing here is Darwin- or Linux-specific, so every libc-derived target gets
 * it from this one file.
 *
 * select rather than poll on purpose: AmigaOS and MorphOS reach sockets
 * through bsdsocket.library, whose primitive is WaitSelect with the same
 * fd_set arguments plus a signal mask. Keeping the portable implementation in
 * select's shape makes those ports a near-direct mapping. They are still not
 * implementation platforms for this class yet -- the file has to be written --
 * but the API above it will not have to change when they are. */
#include <libc/core.h>
#include <Am/Net/SocketPoll.h>
#include <libc/Am/Net/SocketPoll.h>
#include <Am/Net/Socket.h>
#include <Am/Lang/Object.h>
#include <Am/Lang/String.h>
#include <Am/Lang/Int.h>
#include <Am/Lang/Bool.h>
#include <Am/Lang/Array.h>
#include <libc/core_inline_functions.h>
#include <sys/select.h>
#include <sys/time.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <netdb.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* Our stable event bits; the AmLang side declares the same numbers. */
#define AMNET_POLL_READ  1
#define AMNET_POLL_WRITE 2
#define AMNET_POLL_ERROR 4

/* ... and the non-blocking I/O verdicts. */
#define AMNET_POLL_AGAIN  (-1)
#define AMNET_POLL_CLOSED (-2)
#define AMNET_POLL_FAILED (-3)

/* `value` is the union's type name, so the parameter cannot be called that. */
static void am_poll_return_int(function_result *r, int n) {
    r->return_value = (nullable_value) { .flags = PRIMITIVE_INT, .value = (value) { .int_value = n } };
}

/* A Socket keeps its descriptor in object_data, as Socket.c does. */
static int am_poll_fd(aobject *socket_object) {
    if (socket_object == NULL) { return -1; }
    return __unwrap(socket_object)->object_properties.class_object_properties.object_data.value.int_value;
}

static array_holder *am_poll_holder(aobject *array_object) {
    return (array_holder *) ((char *) __unwrap(array_object) + sizeof(aobject));
}

/* SocketPoll holds no per-instance state -- every entry point is static -- but
   a native class still needs its three lifecycle hooks or the unit will not
   link. */
function_result Am_Net_SocketPoll__native_init_0(aobject * const this) {
    function_result r = { .has_return_value = false };
    return r;
}

function_result Am_Net_SocketPoll__native_release_0(aobject * const this) {
    function_result r = { .has_return_value = false };
    return r;
}

function_result Am_Net_SocketPoll__native_mark_children_0(aobject * const this) {
    function_result r = { .has_return_value = false };
    return r;
}

static function_result am_poll_wait(aobject *sockets, aobject *requested, aobject *ready, int timeoutMilliseconds, int wakeFd, bool *woken) {
    function_result __result = { .has_return_value = true };
    __result.return_value = (nullable_value) { .flags = PRIMITIVE_INT, .value = (value) { .int_value = 0 } };

    if (sockets == NULL || requested == NULL || ready == NULL) {
        __throw_simple_exception("SocketPoll.wait needs three arrays", "in Am_Net_SocketPoll_wait_0", &__result);
        return __result;
    }

    array_holder *socket_holder = am_poll_holder(sockets);
    array_holder *requested_holder = am_poll_holder(requested);
    array_holder *ready_holder = am_poll_holder(ready);
    unsigned int count = socket_holder->size;

    /* Every array is indexed alongside `sockets`, so a short one would read
       past its end. Refuse rather than truncate. */
    if (requested_holder->size < count || ready_holder->size < count) {
        __throw_simple_exception("SocketPoll.wait: requested/ready shorter than sockets",
                                 "in Am_Net_SocketPoll_wait_0", &__result);
        return __result;
    }
    if (count == 0 && wakeFd < 0) { return __result; }

    aobject **socket_items = (aobject **) (socket_holder + 1);
    int *requested_items = (int *) (requested_holder + 1);
    int *ready_items = (int *) (ready_holder + 1);

    /* select() rather than poll(), because AmigaOS and MorphOS reach sockets
       through bsdsocket.library whose primitive is WaitSelect -- same fd_set
       arguments plus a signal mask. Writing the one portable implementation in
       select's shape makes those ports a near-direct mapping instead of a
       different design, which is the whole point of putting this in am-net.
       poll() would be marginally nicer on libc alone and has no FD_SETSIZE
       cap, but it has no Amiga counterpart. */
    fd_set read_set, write_set, error_set;
    FD_ZERO(&read_set);
    FD_ZERO(&write_set);
    FD_ZERO(&error_set);
    int highest = -1;

    for (unsigned int i = 0; i < count; ++i) {
        ready_items[i] = 0;             /* cleared before the wait, so a stale
                                           value can never read as ready */
        int fd = am_poll_fd(socket_items[i]);
        if (fd < 0) { continue; }       /* a closed slot is simply skipped */

        /* FD_SET past FD_SETSIZE writes outside the fd_set. Refuse loudly:
           silently dropping the socket would hang the caller, and corrupting
           the stack is worse than either. */
        if (fd >= FD_SETSIZE) {
            __throw_simple_exception("SocketPoll.wait: descriptor exceeds FD_SETSIZE",
                                     "in Am_Net_SocketPoll_wait_0", &__result);
            return __result;
        }

        int want = requested_items[i];
        if (want & AMNET_POLL_READ)  { FD_SET(fd, &read_set); }
        if (want & AMNET_POLL_WRITE) { FD_SET(fd, &write_set); }
        /* Always in the exception set: for TCP it reports out-of-band data
           rather than failure, but a caller asking for ERROR should get
           whatever select can tell it. A broken connection normally surfaces
           as readable with a zero-length read, not here. */
        FD_SET(fd, &error_set);
        if (fd > highest) { highest = fd; }
    }

    if (wakeFd >= FD_SETSIZE) {
        __throw_simple_exception("SocketPoll.waitOrWake: descriptor exceeds FD_SETSIZE",
                                 "in Am_Net_SocketPoll_wait_0", &__result);
        return __result;
    }
    if (wakeFd >= 0) {
        FD_SET(wakeFd, &read_set);
        if (wakeFd > highest) { highest = wakeFd; }
    }

    if (highest < 0) { return __result; }   /* nothing open to wait on */

    struct timeval tv;
    struct timeval *tvp = NULL;
    if (timeoutMilliseconds >= 0) {
        tv.tv_sec = timeoutMilliseconds / 1000;
        tv.tv_usec = (timeoutMilliseconds % 1000) * 1000;
        tvp = &tv;                          /* NULL waits indefinitely */
    }

    int rc;
    do {
        rc = select(highest + 1, &read_set, &write_set, &error_set, tvp);
    } while (rc < 0 && errno == EINTR);     /* a signal is not an error here */

    if (rc < 0) {
        __throw_simple_exception("SocketPoll.wait failed", "in Am_Net_SocketPoll_wait_0", &__result);
        return __result;
    }

    if (wakeFd >= 0 && FD_ISSET(wakeFd, &read_set)) { *woken = true; }

    int signalled = 0;
    for (unsigned int i = 0; i < count; ++i) {
        int fd = am_poll_fd(socket_items[i]);
        if (fd < 0 || fd >= FD_SETSIZE) { continue; }
        int bits = 0;
        if (FD_ISSET(fd, &read_set))  { bits |= AMNET_POLL_READ; }
        if (FD_ISSET(fd, &write_set)) { bits |= AMNET_POLL_WRITE; }
        if (FD_ISSET(fd, &error_set)) { bits |= AMNET_POLL_ERROR; }
        ready_items[i] = bits;
        if (bits != 0) { signalled++; }
    }

    __result.return_value.value.int_value = signalled;
    return __result;
}

function_result Am_Net_SocketPoll_wait_0(aobject *sockets, aobject *requested, aobject *ready, int timeoutMilliseconds) {
    bool woken = false;
    return am_poll_wait(sockets, requested, ready, timeoutMilliseconds, -1, &woken);
}

function_result Am_Net_SocketPoll_waitOrWake_0(aobject *sockets, aobject *requested, aobject *ready, int timeoutMilliseconds, int wakeFd) {
    bool woken = false;
    function_result waited = am_poll_wait(sockets, requested, ready, timeoutMilliseconds, wakeFd, &woken);
    if (waited.exception != NULL) { return waited; }
    function_result __result = { .has_return_value = true };
    __result.return_value = (nullable_value) { .flags = PRIMITIVE_BOOL, .value = (value) { .bool_value = woken } };
    return __result;
}

/* A pipe rather than a socket pair: nothing here needs to be a socket, and it
   costs no network stack. Both ends non-blocking, so a full pipe never stalls
   the sender -- a byte already in there wakes the reader just as well. */
function_result Am_Net_SocketPoll_createWake_0(aobject *fds) {
    function_result __result = { .has_return_value = true };
    __result.return_value = (nullable_value) { .flags = PRIMITIVE_BOOL, .value = (value) { .bool_value = false } };
    array_holder *holder = am_poll_holder(fds);
    if (holder->size < 2) {
        __throw_simple_exception("SocketPoll.createWake needs two slots",
                                 "in Am_Net_SocketPoll_createWake_0", &__result);
        return __result;
    }
    int ends[2];
    if (pipe(ends) != 0) { return __result; }
    fcntl(ends[0], F_SETFL, fcntl(ends[0], F_GETFL, 0) | O_NONBLOCK);
    fcntl(ends[1], F_SETFL, fcntl(ends[1], F_GETFL, 0) | O_NONBLOCK);
    fcntl(ends[0], F_SETFD, FD_CLOEXEC);
    fcntl(ends[1], F_SETFD, FD_CLOEXEC);
    int *items = (int *) (holder + 1);
    items[0] = ends[0];
    items[1] = ends[1];
    __result.return_value.value.bool_value = true;
    return __result;
}

function_result Am_Net_SocketPoll_wake_0(int writeFd) {
    function_result __result = { .has_return_value = false };
    if (writeFd >= 0) {
        char one = 1;
        ssize_t ignored = write(writeFd, &one, 1);
        (void) ignored;
    }
    return __result;
}

function_result Am_Net_SocketPoll_drainWake_0(int readFd) {
    function_result __result = { .has_return_value = false };
    if (readFd >= 0) {
        char bytes[64];
        while (read(readFd, bytes, sizeof(bytes)) > 0) { }
    }
    return __result;
}

function_result Am_Net_SocketPoll_closeWake_0(int fd) {
    function_result __result = { .has_return_value = false };
    if (fd >= 0) { close(fd); }
    return __result;
}

/* IPv4 only, because the reactor's sockets are. Blocks for as long as the
   lookup takes, which is why callers put it on a thread of its own. */
function_result Am_Net_SocketPoll_resolve_0(aobject *hostName) {
    function_result __result = { .has_return_value = true };
    __result.return_value = (nullable_value) { .flags = 0, .value = (value) { .object_value = NULL } };
    if (hostName == NULL) {
        __throw_simple_exception("SocketPoll.resolve: host name is null",
                                 "in Am_Net_SocketPoll_resolve_0", &__result);
        return __result;
    }
    string_holder *host_holder =
        __unwrap(hostName)->object_properties.class_object_properties.object_data.value.custom_value;
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *info = NULL;
    if (getaddrinfo(host_holder->string_value, NULL, &hints, &info) != 0 || info == NULL) {
        __throw_simple_exception("SocketPoll.resolve: host not found",
                                 "in Am_Net_SocketPoll_resolve_0", &__result);
        return __result;
    }
    char text[INET_ADDRSTRLEN];
    const char *written = inet_ntop(AF_INET, &((struct sockaddr_in *) info->ai_addr)->sin_addr, text, sizeof(text));
    freeaddrinfo(info);
    if (written == NULL) {
        __throw_simple_exception("SocketPoll.resolve: bad address",
                                 "in Am_Net_SocketPoll_resolve_0", &__result);
        return __result;
    }
    __result.return_value.value.object_value = __create_string(text, &Am_Lang_String);
    return __result;
}

function_result Am_Net_SocketPoll_setNonBlocking_0(aobject *socket, bool enabled) {
    function_result __result = { .has_return_value = false };
    int fd = am_poll_fd(socket);
    if (fd < 0) {
        __throw_simple_exception("SocketPoll.setNonBlocking: socket is not open",
                                 "in Am_Net_SocketPoll_setNonBlocking_0", &__result);
        return __result;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        __throw_simple_exception("SocketPoll.setNonBlocking: F_GETFL failed",
                                 "in Am_Net_SocketPoll_setNonBlocking_0", &__result);
        return __result;
    }
    int wanted = enabled ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
    if (fcntl(fd, F_SETFL, wanted) < 0) {
        __throw_simple_exception("SocketPoll.setNonBlocking: F_SETFL failed",
                                 "in Am_Net_SocketPoll_setNonBlocking_0", &__result);
        return __result;
    }
    return __result;
}

function_result Am_Net_SocketPoll_startConnect_0(aobject *socket, aobject *hostName, int port) {
    function_result __result = { .has_return_value = true };
    __result.return_value = (nullable_value) { .flags = PRIMITIVE_BOOL, .value = (value) { .bool_value = false } };

    int fd = am_poll_fd(socket);
    if (fd < 0) {
        __throw_simple_exception("SocketPoll.startConnect: socket is not open",
                                 "in Am_Net_SocketPoll_startConnect_0", &__result);
        return __result;
    }
    if (hostName == NULL) {
        __throw_simple_exception("SocketPoll.startConnect: host name is null",
                                 "in Am_Net_SocketPoll_startConnect_0", &__result);
        return __result;
    }
    string_holder *host_holder =
        __unwrap(hostName)->object_properties.class_object_properties.object_data.value.custom_value;

    /* getaddrinfo resolves synchronously, which is the one blocking step left
       in an otherwise non-blocking connect. Asynchronous DNS is a separate
       problem and deliberately not solved here. */
    char port_text[16];
    snprintf(port_text, sizeof(port_text), "%d", port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *info = NULL;
    if (getaddrinfo(host_holder->string_value, port_text, &hints, &info) != 0 || info == NULL) {
        __throw_simple_exception("SocketPoll.startConnect: host not found",
                                 "in Am_Net_SocketPoll_startConnect_0", &__result);
        return __result;
    }

    int rc = connect(fd, info->ai_addr, info->ai_addrlen);
    int saved = errno;
    freeaddrinfo(info);

    if (rc == 0) {
        __result.return_value.value.bool_value = true;   /* connected at once */
        return __result;
    }
    if (saved == EINPROGRESS || saved == EALREADY || saved == EWOULDBLOCK) {
        return __result;                                  /* in progress */
    }
    __throw_simple_exception("SocketPoll.startConnect failed", "in Am_Net_SocketPoll_startConnect_0", &__result);
    return __result;
}

function_result Am_Net_SocketPoll_connectError_0(aobject *socket) {
    function_result __result = { .has_return_value = true };
    __result.return_value = (nullable_value) { .flags = PRIMITIVE_INT, .value = (value) { .int_value = -1 } };
    int fd = am_poll_fd(socket);
    if (fd < 0) { return __result; }
    int error = 0;
    socklen_t length = sizeof(error);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) < 0) { return __result; }
    __result.return_value.value.int_value = error;
    return __result;
}

/* Non-blocking send/receive. These exist because Socket.send/receive throw on
   any negative return, which on an O_NONBLOCK socket turns the routine
   "buffer is full, come back later" into an exception. EAGAIN/EWOULDBLOCK are
   reported as AGAIN here; only genuinely broken connections fail.

   EINTR is retried in-line: a signal arriving mid-call is not a connection
   problem and the caller has no useful way to distinguish it. */
function_result Am_Net_SocketPoll_send_0(aobject *socket, aobject *bytes, long long offset, unsigned int length) {
    function_result __result = { .has_return_value = true };
    int fd = am_poll_fd(socket);
    if (fd < 0 || bytes == NULL) { am_poll_return_int(&__result, AMNET_POLL_FAILED); return __result; }

    array_holder *array = am_poll_holder(bytes);
    if (offset < 0 || (unsigned long long) offset + length > array->size) {
        __throw_simple_exception("SocketPoll.send: length exceeds the array",
                                 "in Am_Net_SocketPoll_send_0", &__result);
        return __result;
    }
    if (length == 0) { am_poll_return_int(&__result, 0); return __result; }

    ssize_t sent;
    do {
#ifdef MSG_NOSIGNAL
        sent = send(fd, array->array_data + offset, (size_t) length, MSG_NOSIGNAL);
#else
        sent = send(fd, array->array_data + offset, (size_t) length, 0);
#endif
    } while (sent < 0 && errno == EINTR);

    if (sent >= 0) { am_poll_return_int(&__result, (int) sent); return __result; }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
        am_poll_return_int(&__result, AMNET_POLL_AGAIN);
    } else {
        am_poll_return_int(&__result, AMNET_POLL_FAILED);
    }
    return __result;
}

function_result Am_Net_SocketPoll_receive_0(aobject *socket, aobject *bytes, long long offset, unsigned int length) {
    function_result __result = { .has_return_value = true };
    int fd = am_poll_fd(socket);
    if (fd < 0 || bytes == NULL) { am_poll_return_int(&__result, AMNET_POLL_FAILED); return __result; }

    array_holder *array = am_poll_holder(bytes);
    if (offset < 0 || (unsigned long long) offset + length > array->size) {
        __throw_simple_exception("SocketPoll.receive: length exceeds the array",
                                 "in Am_Net_SocketPoll_receive_0", &__result);
        return __result;
    }
    if (length == 0) { am_poll_return_int(&__result, 0); return __result; }

    ssize_t got;
    do {
        got = recv(fd, array->array_data + offset, (size_t) length, 0);
    } while (got < 0 && errno == EINTR);

    /* A zero-length read on a readable socket is end of stream, reported as
       CLOSED rather than 0 so a caller cannot read it as "nothing yet" and
       spin forever. */
    if (got > 0) { am_poll_return_int(&__result, (int) got); return __result; }
    if (got == 0) { am_poll_return_int(&__result, AMNET_POLL_CLOSED); return __result; }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
        am_poll_return_int(&__result, AMNET_POLL_AGAIN);
    } else {
        am_poll_return_int(&__result, AMNET_POLL_FAILED);
    }
    return __result;
}
