#ifndef COMPAT_H_
#define COMPAT_H_

/*
 * Platform support that sits on top of the socket layer declared in address.h.
 *
 * address.h already selects the socket headers for each backend (Winsock,
 * lwIP, Zephyr POSIX, or the host POSIX headers). This header adds the small
 * set of remaining POSIX facilities libpeer relies on -- select()/timeval,
 * close-on-descriptor semantics, and a millisecond sleep -- so that the
 * translation units do not each need their own platform switch.
 *
 * On Windows the socket headers must be included before <windows.h>; pulling
 * address.h first guarantees that ordering.
 */

#include "config.h"
#include "address.h"

#if CONFIG_USE_WINDOWS

#include <io.h>
#include <process.h>

#ifndef usleep
#define usleep(usec) Sleep((DWORD)((usec) / 1000))
#endif

#ifndef sleep
#define sleep(sec) Sleep((DWORD)((sec) * 1000))
#endif

/*
 * Winsock supplies fd_set/FD_SET/FD_ISSET/select and struct timeval, but it has
 * no notion of the POSIX "nfds" argument; callers pass 0. Descriptor values are
 * SOCKET handles and are checked with SOCKET_IS_VALID rather than "< 0".
 */

#else

#include <sys/select.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#endif

#endif  // COMPAT_H_
