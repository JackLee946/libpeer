#ifndef SOCKET_H_
#define SOCKET_H_

#include "address.h"

/*
 * A socket descriptor is an int on POSIX but a 64-bit handle (SOCKET) on Win64,
 * where the only invalid value is INVALID_SOCKET (~0) and descriptors are
 * unsigned. Keep it behind a type and a predicate so 64-bit Windows does not
 * silently truncate the handle and so validity checks are portable.
 */
#if CONFIG_USE_WINDOWS
typedef SOCKET SocketHandle;
#define SOCKET_INVALID INVALID_SOCKET
#define SOCKET_IS_VALID(fd) ((fd) != INVALID_SOCKET)
#else
typedef int SocketHandle;
#define SOCKET_INVALID (-1)
#define SOCKET_IS_VALID(fd) ((fd) >= 0)
#endif

typedef struct UdpSocket {
  SocketHandle fd;
  Address bind_addr;
} UdpSocket;

typedef struct TcpSocket {
  SocketHandle fd;
  Address bind_addr;
} TcpSocket;

int socket_global_init();
void socket_global_deinit();
const char* socket_last_error_string();

int udp_socket_open(UdpSocket* udp_socket, int family, int port);

int udp_socket_bind(UdpSocket* udp_socket, int port);

void udp_socket_close(UdpSocket* udp_socket);

int udp_socket_sendto(UdpSocket* udp_socket, Address* bind_addr, const uint8_t* buf, int len);

int udp_socket_recvfrom(UdpSocket* udp_sock, Address* bind_addr, uint8_t* buf, int len);

int udp_socket_add_multicast_group(UdpSocket* udp_socket, Address* mcast_addr);

int tcp_socket_open(TcpSocket* tcp_socket, int family);

int tcp_socket_connect(TcpSocket* tcp_socket, Address* addr);

void tcp_socket_close(TcpSocket* tcp_socket);

int tcp_socket_send(TcpSocket* tcp_socket, const uint8_t* buf, int len);

int tcp_socket_recv(TcpSocket* tcp_socket, uint8_t* buf, int len);

#endif  // SOCKET_H_
