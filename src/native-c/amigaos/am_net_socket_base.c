#include <stddef.h>

struct Library;

// The weak SocketBase, for programs that do not link am-ssl. In a file of its
// own because the AmigaOS linker binds an object's use of a weak symbol to the
// object's own definition, even when a strong one wins everywhere else. In
// Socket.c that gave a program with am-ssl two of them: Socket.c switched one
// per task while every other file called through the other, the main task's.
__attribute__((weak)) struct Library *SocketBase = NULL;
