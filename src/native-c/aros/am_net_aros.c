/* bsdsocket.library on AROS, one library base per task. See am_net_aros.h. */
#define AM_NET_AROS_IMPL
#include <aros/am_net_aros.h>

#include <stdlib.h>
#include <errno.h>
#include <pthread.h>
#include <aros/libcall.h>
#include <aros/symbolsets.h>
#include <bsdsocket/socketbasetags.h>
#include <exec/tasks.h>
#include <utility/tagitem.h>

/* libnet's autoinit opens this for the main task before main() runs. */
extern struct Library *SocketBase;

/* One entry per task that has used sockets. Prepended, and removed only by
 * the task itself when its thread ends, so an entry never changes owner. */
struct am_net_task_base {
    struct Task *task;
    struct Library *base;
    int owned;                      /* opened here, so closed here */
    struct am_net_task_base *next;
};

static struct am_net_task_base *am_net_bases = NULL;
static pthread_key_t am_net_key;
static pthread_once_t am_net_key_once = PTHREAD_ONCE_INIT;
static int am_net_key_ok = 0;
static struct Task *am_net_main_task = NULL;

void am_net_aros_set_main_task(void)
{
    Forbid();
    am_net_main_task = FindTask(NULL);
    Permit();
}

/* Constructors run on the main task before main(), as libnet's autoinit
 * does, so main is known even where Socket's #runOnStartup hook is not
 * called (amlc's generated test runner calls no such hooks). Without this
 * the first task to use a socket was taken to be main: a worker thread then
 * used main's base, socket() failed in it, and its entry was never removed,
 * so a later task at the same address inherited a base it did not own. */
static void am_net_aros_main_ctor(void)
{
    am_net_aros_set_main_task();
}
ADD2CTORS(am_net_aros_main_ctor, 0);

static void am_net_close_task_base(struct am_net_task_base *entry)
{
    struct am_net_task_base **link;
    Forbid();
    for (link = &am_net_bases; *link != NULL; link = &(*link)->next) {
        if (*link == entry) {
            *link = entry->next;
            break;
        }
    }
    Permit();
    /* A base must be closed by the task that opened it, which this is: a
     * thread's key destructor runs on that thread before its task ends. */
    if (entry->owned) {
        CloseLibrary(entry->base);
    }
    free(entry);
}

static void am_net_thread_end(void *value)
{
    if (value != NULL) {
        am_net_close_task_base((struct am_net_task_base *) value);
    }
}

static void am_net_make_key(void)
{
    am_net_key_ok = pthread_key_create(&am_net_key, am_net_thread_end) == 0;
}

static struct am_net_task_base *am_net_find(struct Task *me)
{
    struct am_net_task_base *entry;
    Forbid();
    for (entry = am_net_bases; entry != NULL && entry->task != me; entry = entry->next) {
    }
    Permit();
    return entry;
}

/* bsdsocket.library reports errors through a pointer each opener registers;
 * libnet's autoinit does this for the main task's base. */
static void am_net_set_errno_ptr(struct Library *base)
{
    struct TagItem tags[] = {
        { SBTM_SETVAL(SBTC_ERRNOPTR(sizeof(errno))), (IPTR) &errno },
        { TAG_END, 0 }
    };
    __SocketBaseTagList_WB(base, tags);
}

struct Library *am_net_aros_socket_base(void)
{
    struct Task *me = FindTask(NULL);
    struct am_net_task_base *entry = am_net_find(me);
    struct Library *base;

    if (entry != NULL) {
        return entry->base;
    }

    pthread_once(&am_net_key_once, am_net_make_key);

    /* The main task uses the base libnet's autoinit opened for it; the
     * constructor above names it. Any other task opens a base of its own. */
    Forbid();
    int claim_global = me == am_net_main_task && SocketBase != NULL;
    Permit();

    if (claim_global) {
        base = SocketBase;
    } else {
        base = OpenLibrary((STRPTR) "bsdsocket.library", 4);
        if (base == NULL) {
            return NULL;
        }
        am_net_set_errno_ptr(base);
    }

    entry = (struct am_net_task_base *) malloc(sizeof(*entry));
    if (entry == NULL) {
        if (!claim_global) {
            CloseLibrary(base);
        }
        return NULL;
    }
    entry->task = me;
    entry->base = base;
    entry->owned = !claim_global;
    Forbid();
    entry->next = am_net_bases;
    am_net_bases = entry;
    Permit();

    /* Close the base when this thread ends. The main task keeps libnet's,
     * which libnet closes at exit. A task that is not a pthread keeps its
     * entry until the program ends. */
    if (entry->owned && am_net_key_ok) {
        pthread_setspecific(am_net_key, entry);
    }
    return base;
}

/* Neither the ABIv11 SDK nor any other AROS link archive has getaddrinfo,
 * freeaddrinfo or inet_ntop (netdb.h declares struct addrinfo but not the
 * functions), so they are defined here as bsdsocket.library calls. LVO
 * numbers per include/defines/bsdsocket.h. */
#undef getaddrinfo
#undef freeaddrinfo
#undef inet_ntop

int getaddrinfo(const char *node, const char *service,
                const struct addrinfo *hints, struct addrinfo **res)
{
    struct Library *base = am_net_aros_socket_base();
    if (base == NULL) {
        return EAI_FAIL;
    }
    return AROS_LC4(LONG, RS_getaddrinfo,
        AROS_LCA(const char *, node, A0),
        AROS_LCA(const char *, service, A1),
        AROS_LCA(const struct addrinfo *, hints, A2),
        AROS_LCA(struct addrinfo **, res, A3),
        struct Library *, base, 136, BSDSocket);
}

void freeaddrinfo(struct addrinfo *ai)
{
    struct Library *base = am_net_aros_socket_base();
    if (base == NULL) {
        return;
    }
    AROS_LC1NR(void, RS_freeaddrinfo,
        AROS_LCA(struct addrinfo *, ai, A0),
        struct Library *, base, 135, BSDSocket);
}

const char *inet_ntop(int af, const void *src, char *dst, socklen_t len)
{
    struct Library *base = am_net_aros_socket_base();
    if (base == NULL) {
        return NULL;
    }
    return AROS_LC4(STRPTR, RS_inet_ntop,
        AROS_LCA(LONG, af, D0),
        AROS_LCA(void *, (void *) src, A0),
        AROS_LCA(char *, dst, A1),
        AROS_LCA(LONG, len, D1),
        struct Library *, base, 100, BSDSocket);
}

/* arpa/inet.h maps inet_ntop to __inet_ntop at call sites that include it. */
const char *__inet_ntop(int af, const void *src, char *dst, socklen_t len)
{
    return inet_ntop(af, src, dst, len);
}
