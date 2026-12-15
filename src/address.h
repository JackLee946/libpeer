#ifndef ADDRESS_H_
#define ADDRESS_H_

#include <stdint.h>

#include "config.h"

#if CONFIG_USE_ZEPHYR
#include <zephyr/posix/arpa/inet.h>
#include <zephyr/posix/netinet/in.h>
#include <zephyr/posix/sys/socket.h>
#include <zephyr/posix/unistd.h>
#elif CONFIG_USE_LWIP
#include <lwip/sockets.h>
#elif CONFIG_USE_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
/*
 * mswsock.h 提供 SIO_UDP_CONNRESET（UDP socket 的 ICMP 错误上报开关）。
 * 必须在 winsock2.h 之后、且不要定义 _WINSOCKAPI_，否则会退化成旧头文件。
 */
#include <mswsock.h>
// Winsock declares the socket length parameter as int; provide the POSIX name
// so the shared socket code compiles unchanged.
#ifndef HAVE_SOCKLEN_T
typedef int socklen_t;
#define HAVE_SOCKLEN_T 1
#endif
#ifndef _SSIZE_T_DEFINED
typedef SSIZE_T ssize_t;
#define _SSIZE_T_DEFINED 1
#endif
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#define ADDRSTRLEN INET6_ADDRSTRLEN

typedef struct Address {
  uint8_t family;
  struct sockaddr_in sin;
  struct sockaddr_in6 sin6;
  uint16_t port;
} Address;

void addr_set_family(Address* addr, int family);

void addr_set_port(Address* addr, uint16_t port);

int addr_inet6_validate(const char* ipv6, size_t len, Address* addr);

int addr_inet_validate(const char* ipv4, size_t len, Address* addr);

int addr_to_string(const Address* addr, char* buf, size_t len);

int addr_from_string(const char* str, Address* addr);

int addr_equal(const Address* a, const Address* b);

#endif  // ADDRESS_H_
