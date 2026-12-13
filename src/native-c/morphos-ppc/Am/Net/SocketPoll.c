/* Readiness for many sockets at once -- the bsdsocket.library route.
 * See Am/Net/SocketPoll.aml for the contract.
 *
 * Why its own file and not the libc one: amigaos and morphos-ppc both extend
 * `libc`, so without this they would compile src/native-c/libc/.../SocketPoll.c
 * and fail on getaddrinfo (bsdsocket has none) and on fcntl (the non-blocking
 * flag is an ioctl here). The wait itself is WaitSelect, which takes select's
 * fd_set arguments plus a signal mask -- which is why the portable version was
 * written in select's shape.
 *
 * errno works because Socket.c installs the per-task errno pointer with
 * SetErrnoPtr() when it opens bsdsocket.library; this file must therefore only
 * be called on a task that has created a Socket, which is the only way to get
 * one of these calls anything to work on.
 */
#include <libc/core.h>
#include <Am/Net/SocketPoll.h>
#include <morphos-ppc/Am/Net/SocketPoll.h>
#include <Am/Net/Socket.h>
#include <morphos-ppc/Am/Net/Socket.h>
#include <Am/Lang/Object.h>
#include <Am/Lang/String.h>
#include <Am/Lang/Int.h>
#include <Am/Lang/Bool.h>
#include <Am/Lang/Array.h>
#include <libc/core_inline_functions.h>

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <proto/exec.h>
#include <proto/socket.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <netdb.h>

/* Every bsdsocket call below goes through the calling task's own base (Socket.c,
   Redmine #1160). After the includes, so proto/socket.h's declaration of the
   global is untouched. */
extern struct Library *am_net_task_socket_base(void);
#define SocketBase am_net_task_socket_base()

/* Our stable event bits; the AmLang side declares the same numbers. */
#define AMNET_POLL_READ  1
#define AMNET_POLL_WRITE 2
#define AMNET_POLL_ERROR 4

/* ... and the non-blocking I/O verdicts. */
#define AMNET_POLL_AGAIN  (-1)
#define AMNET_POLL_CLOSED (-2)
#define AMNET_POLL_FAILED (-3)

/* bsdsocket's non-blocking toggle, guarded so a leaner SDK still builds.
   Mirrors the same guard in this platform's Socket.c. */
#ifndef FIONBIO
#define FIONBIO 0x8004667eUL
#endif

/* bsdsocket keeps its own error code. Reading the C library's `errno` is
   wrong here: AmigaOS's Socket.c never calls SetErrnoPtr(), so `errno` holds
   whatever libnix last wrote. Errno() asks bsdsocket.library itself and is
   correct on both AmigaOS and MorphOS. */
static int am_poll_errno(void) {
    return (int) Errno();
}

/* A Socket keeps its descriptor in object_data, as Socket.c does. */
static int am_poll_fd(aobject *socket_object) {
    if (socket_object == NULL) { return -1; }
    return __unwrap(socket_object)->object_properties.class_object_properties.object_data.value.int_value;
}

static array_holder *am_poll_holder(aobject *array_object) {
    return (array_holder *) ((char *) __unwrap(array_object) + sizeof(aobject));
}

/* `value` is the union's type name, so the parameter cannot be called that. */
static void am_poll_return_int(function_result *r, int n) {
    r->return_value = (nullable_value) { .flags = PRIMITIVE_INT, .value = (value) { .int_value = n } };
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

/* Every entry point calls this first. bsdsocket.library is PER TASK: the
   global SocketBase that proto/socket.h's inlines dereference has to be the
   base belonging to the task making the call, and only Socket.c's registry
   knows how to arrange that. A pool worker that creates its own sockets and
   then polls them is exactly the case this covers -- without it, IoctlSocket
   answers EBADF (errno 9) for the worker's own descriptor. */
static int am_poll_ready(void) {
    return am_net_ensure_socket_base();
}

/* The wake-up. There is no pipe to put in WaitSelect's fd_sets, but there is
   its signal mask: the worker owns an Exec signal bit, and wake() Signal()s it.
   A "descriptor" is an index into this table, the same number for both ends,
   so it can still travel between threads as a plain Int.

   The bit can only be allocated by the task that waits on it, so it is taken
   on the first waitOrWake. A wake() that arrives before then is kept in
   `pending` and makes that first wait return at once. */
#define AM_WAKE_SLOTS 64

struct am_wake_slot {
    int used;               /* ends still open: 2, 1 or 0 */
    struct Task *task;      /* the waiting task, once it has waited */
    BYTE bit;               /* its signal bit, -1 when none could be had */
    volatile int pending;   /* woken but not yet drained */
};

static struct am_wake_slot am_wake_slots[AM_WAKE_SLOTS];

static struct am_wake_slot *am_wake_slot(int slot) {
    if (slot < 0 || slot >= AM_WAKE_SLOTS) { return NULL; }
    if (am_wake_slots[slot].used == 0) { return NULL; }
    return &am_wake_slots[slot];
}

/* The signal mask to wait on, binding the slot to this task on first use. */
static ULONG am_wake_bind(struct am_wake_slot *wake) {
    if (wake == NULL) { return 0; }
    if (wake->task == NULL) {
        BYTE bit = AllocSignal(-1);
        Forbid();
        wake->bit = bit;
        wake->task = FindTask(NULL);
        Permit();
    }
    if (wake->task != FindTask(NULL) || wake->bit < 0) { return 0; }
    return 1UL << wake->bit;
}

/* wakeSlot < 0 is a plain wait. */
static function_result am_poll_wait(aobject *sockets, aobject *requested, aobject *ready, int timeoutMilliseconds,
                                    int wakeSlot, bool *woken) {
    function_result __result = { .has_return_value = true };
    __result.return_value = (nullable_value) { .flags = PRIMITIVE_INT, .value = (value) { .int_value = 0 } };

    am_poll_ready();
    if (sockets == NULL || requested == NULL || ready == NULL) {
        __throw_simple_exception("SocketPoll.wait: null array",
                                 "in Am_Net_SocketPoll_wait_0", &__result);
        return __result;
    }

    array_holder *socket_array = am_poll_holder(sockets);
    array_holder *requested_array = am_poll_holder(requested);
    array_holder *ready_array = am_poll_holder(ready);

    unsigned long long count = socket_array->size;
    if (requested_array->size < count || ready_array->size < count) {
        __throw_simple_exception("SocketPoll.wait: requested/ready shorter than sockets",
                                 "in Am_Net_SocketPoll_wait_0", &__result);
        return __result;
    }

    int *requested_bits = (int *) requested_array->array_data;
    int *ready_bits = (int *) ready_array->array_data;
    aobject **socket_objects = (aobject **) socket_array->array_data;

    /* Clear every entry before waiting, so a stale value from a previous call
       can never be read as readiness. */
    for (unsigned long long i = 0; i < count; i++) { ready_bits[i] = 0; }

    struct am_wake_slot *wake = am_wake_slot(wakeSlot);
    ULONG wake_mask = am_wake_bind(wake);
    if (count == 0 && wake == NULL) { return __result; }

    fd_set read_set, write_set, error_set;
    FD_ZERO(&read_set);
    FD_ZERO(&write_set);
    FD_ZERO(&error_set);

    int highest = -1;
    for (unsigned long long i = 0; i < count; i++) {
        int fd = am_poll_fd(socket_objects[i]);
        if (fd < 0) { continue; }
        if (fd >= FD_SETSIZE) {
            __throw_simple_exception("SocketPoll.wait: descriptor above FD_SETSIZE",
                                     "in Am_Net_SocketPoll_wait_0", &__result);
            return __result;
        }
        int bits = requested_bits[i];
        if (bits & AMNET_POLL_READ)  { FD_SET(fd, &read_set); }
        if (bits & AMNET_POLL_WRITE) { FD_SET(fd, &write_set); }
        FD_SET(fd, &error_set);
        if (fd > highest) { highest = fd; }
    }
    if (highest < 0 && wake == NULL) { return __result; }

    /* A wake-up that came before there was a bit to signal, or that was never
       drained, must not wait at all. Without a bit the wait is kept short, so
       wake-ups are at worst a poll. */
    if (wake != NULL && wake->pending) { timeoutMilliseconds = 0; }
    if (wake != NULL && wake_mask == 0 && (timeoutMilliseconds < 0 || timeoutMilliseconds > 20)) {
        timeoutMilliseconds = 20;
    }

    struct timeval tv;
    struct timeval *tv_pointer = NULL;
    if (timeoutMilliseconds >= 0) {
        tv.tv_sec = timeoutMilliseconds / 1000;
        tv.tv_usec = (timeoutMilliseconds % 1000) * 1000;
        tv_pointer = &tv;
    }

    /* WaitSelect rather than select: bsdsocket.library's primitive takes the
       same fd_set arguments plus a signal mask. NULL for the mask means "no
       Exec signals", i.e. exactly select's behaviour. With no sockets at all it
       is a Wait() with a timeout. On return the mask holds the signals that
       arrived, and those are cleared, as Wait() does. */
    ULONG signals = wake_mask;
    long signalled = WaitSelect(highest + 1, &read_set, &write_set, &error_set, tv_pointer,
                                wake_mask != 0 ? &signals : NULL);
    if (wake != NULL && ((wake_mask != 0 && (signals & wake_mask) != 0) || wake->pending)) {
        *woken = true;
    }
    if (highest < 0) { return __result; }
    if (signalled < 0) {
        /* EINTR is not a failure of the wait; report nothing ready and let the
           caller come back. */
        if (am_poll_errno() == EINTR) { return __result; }
        __throw_simple_exception("SocketPoll.wait: WaitSelect failed",
                                 "in Am_Net_SocketPoll_wait_0", &__result);
        return __result;
    }
    if (signalled == 0) { return __result; }

    int live = 0;
    for (unsigned long long i = 0; i < count; i++) {
        int fd = am_poll_fd(socket_objects[i]);
        if (fd < 0) { continue; }
        int bits = 0;
        if (FD_ISSET(fd, &read_set))  { bits |= AMNET_POLL_READ; }
        if (FD_ISSET(fd, &write_set)) { bits |= AMNET_POLL_WRITE; }
        if (FD_ISSET(fd, &error_set)) { bits |= AMNET_POLL_ERROR; }
        ready_bits[i] = bits;
        if (bits != 0) { live++; }
    }
    __result.return_value.value.int_value = live;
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

function_result Am_Net_SocketPoll_setNonBlocking_0(aobject *socket, bool enabled) {
    function_result __result = { .has_return_value = false };
    am_poll_ready();
    int fd = am_poll_fd(socket);
    if (fd < 0) {
        __throw_simple_exception("SocketPoll.setNonBlocking: socket is not open",
                                 "in Am_Net_SocketPoll_setNonBlocking_0", &__result);
        return __result;
    }
    /* No fcntl on bsdsocket: the flag is an ioctl. */
    long nonBlocking = enabled ? 1 : 0;
    if (IoctlSocket(fd, FIONBIO, (char *) &nonBlocking) < 0) {
        /* The code is in the message because there is no other way to see it
           from AmLang, and this call failing on a worker task but not on the
           main one is exactly the kind of thing that needs the number. */
        static char message[80];
        snprintf(message, sizeof(message),
                 "SocketPoll.setNonBlocking: FIONBIO failed, fd %d errno %d",
                 fd, am_poll_errno());
        __throw_simple_exception(message, "in Am_Net_SocketPoll_setNonBlocking_0", &__result);
        return __result;
    }
    return __result;
}

function_result Am_Net_SocketPoll_startConnect_0(aobject *socket, aobject *hostName, int port) {
    function_result __result = { .has_return_value = true };
    __result.return_value = (nullable_value) { .flags = PRIMITIVE_BOOL, .value = (value) { .bool_value = false } };

    am_poll_ready();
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

    /* gethostbyname, not getaddrinfo: bsdsocket has no getaddrinfo, and the
       resolve is synchronous here either way -- asynchronous DNS is a separate
       problem and deliberately not solved. */
    struct sockaddr_in peer;
    memset(&peer, 0, sizeof(peer));
    /* A dotted address -- what SocketPoll.resolve hands back -- needs no
       lookup, and not every stack's gethostbyname takes one. */
    unsigned long numeric = inet_addr((STRPTR) host_holder->string_value);
    if (numeric != INADDR_NONE) {
        peer.sin_addr.s_addr = numeric;
    } else {
        struct hostent *he = gethostbyname((STRPTR) host_holder->string_value);
        if (he == NULL || he->h_addr_list[0] == NULL) {
            __throw_simple_exception("SocketPoll.startConnect: host not found",
                                     "in Am_Net_SocketPoll_startConnect_0", &__result);
            return __result;
        }
        peer.sin_addr = *(struct in_addr *) he->h_addr_list[0];
    }
    peer.sin_family = AF_INET;
    peer.sin_port   = htons(port);
    /* bsdsocket-on-Amiga expects a non-zero sin_len, as Socket.c notes. */
    peer.sin_len    = sizeof(struct in_addr);

    int rc = connect(fd, (struct sockaddr *) &peer, sizeof(peer));
    if (rc == 0) {
        __result.return_value.value.bool_value = true;   /* connected at once */
        return __result;
    }
    int code = am_poll_errno();
    if (code == EINPROGRESS || code == EALREADY || code == EWOULDBLOCK) {
        return __result;                                  /* in progress */
    }
    /* The code is in the message because there is no other way to see it from
       AmLang, and a bare "failed" on an Amiga TCP stack is not actionable. */
    static char message[64];
    snprintf(message, sizeof(message), "SocketPoll.startConnect failed, errno %d", code);
    __throw_simple_exception(message, "in Am_Net_SocketPoll_startConnect_0", &__result);
    return __result;
}

function_result Am_Net_SocketPoll_connectError_0(aobject *socket) {
    function_result __result = { .has_return_value = true };
    __result.return_value = (nullable_value) { .flags = PRIMITIVE_INT, .value = (value) { .int_value = -1 } };
    am_poll_ready();
    int fd = am_poll_fd(socket);
    if (fd < 0) { return __result; }
    int error = 0;
    /* MorphOS's bsdsocket getsockopt takes a LONG* length and has no
       socklen_t; AmigaOS's wants socklen_t. Hence one file each. */
    LONG length = sizeof(error);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *) &error, &length) < 0) { return __result; }
    __result.return_value.value.int_value = error;
    return __result;
}

/* Non-blocking send/receive. These exist because Socket.send/receive throw on
   any negative return, which on a non-blocking socket turns the routine
   "buffer is full, come back later" into an exception. */
function_result Am_Net_SocketPoll_send_0(aobject *socket, aobject *bytes, long long offset, unsigned int length) {
    function_result __result = { .has_return_value = true };
    am_poll_ready();
    int fd = am_poll_fd(socket);
    if (fd < 0 || bytes == NULL) { am_poll_return_int(&__result, AMNET_POLL_FAILED); return __result; }

    array_holder *array = am_poll_holder(bytes);
    if (offset < 0 || (unsigned long long) offset + length > array->size) {
        __throw_simple_exception("SocketPoll.send: length exceeds the array",
                                 "in Am_Net_SocketPoll_send_0", &__result);
        return __result;
    }
    if (length == 0) { am_poll_return_int(&__result, 0); return __result; }

    int sent;
    do {
        sent = send(fd, array->array_data + offset, (int) length, 0);
    } while (sent < 0 && am_poll_errno() == EINTR);

    if (sent >= 0) { am_poll_return_int(&__result, sent); return __result; }
    int send_code = am_poll_errno();
    if (send_code == EAGAIN || send_code == EWOULDBLOCK) {
        am_poll_return_int(&__result, AMNET_POLL_AGAIN);
    } else {
        am_poll_return_int(&__result, AMNET_POLL_FAILED);
    }
    return __result;
}

function_result Am_Net_SocketPoll_receive_0(aobject *socket, aobject *bytes, long long offset, unsigned int length) {
    function_result __result = { .has_return_value = true };
    am_poll_ready();
    int fd = am_poll_fd(socket);
    if (fd < 0 || bytes == NULL) { am_poll_return_int(&__result, AMNET_POLL_FAILED); return __result; }

    array_holder *array = am_poll_holder(bytes);
    if (offset < 0 || (unsigned long long) offset + length > array->size) {
        __throw_simple_exception("SocketPoll.receive: length exceeds the array",
                                 "in Am_Net_SocketPoll_receive_0", &__result);
        return __result;
    }
    if (length == 0) { am_poll_return_int(&__result, 0); return __result; }

    int got;
    do {
        got = recv(fd, array->array_data + offset, (int) length, 0);
    } while (got < 0 && am_poll_errno() == EINTR);

    /* A zero-length read on a readable socket is end of stream, reported as
       CLOSED rather than 0 so a caller cannot read it as "nothing yet". */
    if (got > 0) { am_poll_return_int(&__result, got); return __result; }
    if (got == 0) { am_poll_return_int(&__result, AMNET_POLL_CLOSED); return __result; }
    int recv_code = am_poll_errno();
    if (recv_code == EAGAIN || recv_code == EWOULDBLOCK) {
        am_poll_return_int(&__result, AMNET_POLL_AGAIN);
    } else {
        am_poll_return_int(&__result, AMNET_POLL_FAILED);
    }
    return __result;
}

/* Both ends get the same slot number; see am_wake_slot above. Needs no
   bsdsocket, so it works on a task that has never opened a socket. */
function_result Am_Net_SocketPoll_createWake_0(aobject *fds) {
    function_result __result = { .has_return_value = true };
    __result.return_value = (nullable_value) { .flags = PRIMITIVE_BOOL, .value = (value) { .bool_value = false } };
    array_holder *holder = am_poll_holder(fds);
    if (holder->size < 2) {
        __throw_simple_exception("SocketPoll.createWake needs two slots",
                                 "in Am_Net_SocketPoll_createWake_0", &__result);
        return __result;
    }
    int found = -1;
    Forbid();
    for (int i = 0; i < AM_WAKE_SLOTS; i++) {
        if (am_wake_slots[i].used == 0) {
            am_wake_slots[i].used = 2;
            am_wake_slots[i].task = NULL;
            am_wake_slots[i].bit = -1;
            am_wake_slots[i].pending = 0;
            found = i;
            break;
        }
    }
    Permit();
    if (found < 0) { return __result; }
    int *items = (int *) holder->array_data;
    items[0] = found;
    items[1] = found;
    __result.return_value.value.bool_value = true;
    return __result;
}

/* Callable from any task. Forbid() keeps the slot from being bound or freed
   halfway through. */
function_result Am_Net_SocketPoll_wake_0(int writeFd) {
    function_result __result = { .has_return_value = false };
    Forbid();
    struct am_wake_slot *wake = am_wake_slot(writeFd);
    if (wake != NULL) {
        wake->pending = 1;
        if (wake->task != NULL && wake->bit >= 0) { Signal(wake->task, 1UL << wake->bit); }
    }
    Permit();
    return __result;
}

function_result Am_Net_SocketPoll_drainWake_0(int readFd) {
    function_result __result = { .has_return_value = false };
    struct am_wake_slot *wake = am_wake_slot(readFd);
    if (wake != NULL) {
        wake->pending = 0;
        /* A Signal() after the wait returned would otherwise wake the next
           wait for nothing; harmless, but drained like the pipe is. */
        if (wake->task == FindTask(NULL) && wake->bit >= 0) { SetSignal(0, 1UL << wake->bit); }
    }
    return __result;
}

/* The slot is freed once both ends are closed. The signal bit is not freed:
   only its own task could do that, and the pool closes the ends after its
   workers have ended, which frees their bits with them. */
function_result Am_Net_SocketPoll_closeWake_0(int fd) {
    function_result __result = { .has_return_value = false };
    Forbid();
    struct am_wake_slot *wake = am_wake_slot(fd);
    if (wake != NULL) {
        wake->used = wake->used - 1;
        if (wake->used == 0) {
            wake->task = NULL;
            wake->bit = -1;
            wake->pending = 0;
        }
    }
    Permit();
    return __result;
}

/* IPv4 only, like the reactor. Blocks for the whole lookup, which is why the
   pool runs it on a thread of its own; that thread gets its own bsdsocket base
   through am_poll_ready(). */
function_result Am_Net_SocketPoll_resolve_0(aobject *hostName) {
    function_result __result = { .has_return_value = true };
    __result.return_value = (nullable_value) { .flags = 0, .value = (value) { .object_value = NULL } };
    if (hostName == NULL) {
        __throw_simple_exception("SocketPoll.resolve: host name is null",
                                 "in Am_Net_SocketPoll_resolve_0", &__result);
        return __result;
    }
    if (!am_poll_ready()) {
        __throw_simple_exception("SocketPoll.resolve: no bsdsocket.library",
                                 "in Am_Net_SocketPoll_resolve_0", &__result);
        return __result;
    }
    string_holder *host_holder =
        __unwrap(hostName)->object_properties.class_object_properties.object_data.value.custom_value;
    struct hostent *he = gethostbyname((STRPTR) host_holder->string_value);
    if (he == NULL || he->h_addr_list[0] == NULL || he->h_length < 4) {
        __throw_simple_exception("SocketPoll.resolve: host not found",
                                 "in Am_Net_SocketPoll_resolve_0", &__result);
        return __result;
    }
    /* By hand rather than Inet_NtoA, whose buffer is shared. */
    unsigned char *a = (unsigned char *) he->h_addr_list[0];
    char text[16];
    snprintf(text, sizeof(text), "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
    __result.return_value.value.object_value = __create_string(text, &Am_Lang_String);
    return __result;
}
