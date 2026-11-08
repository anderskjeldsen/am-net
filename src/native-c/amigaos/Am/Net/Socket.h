#pragma once
#include <libc/core.h>
#include <Am/Net/Socket.h>
#include <Am/Lang/ClassRef.h>
#include <Am/Lang/Object.h>
#include <Am/Net/AddressFamily.h>
#include <Am/Net/SocketType.h>
#include <Am/Net/ProtocolFamily.h>
#include <Am/Lang/String.h>
#include <Am/Lang/Int.h>
#include <Am/Lang/UInt.h>
#include <Am/Lang/UByte.h>
#include <Am/Lang/Array.h>

// Per-task bsdsocket.library bring-up, shared with SocketPoll.c. Opens the
// library for the calling task if it has not already, installs the tc_Launch
// handler that keeps the global SocketBase pointing at THIS task's base, and
// returns non-zero on success. Idempotent.
int am_net_ensure_socket_base(void);
