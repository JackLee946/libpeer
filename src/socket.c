#include <errno.h>
#include <string.h>

#include "socket.h"
#include "utils.h"

#if CONFIG_USE_WINDOWS
#define socket_close_handle(fd) closesocket(fd)
#else
#define socket_close_handle(fd) close(fd)
#endif

static int socket_last_error() {
#if CONFIG_USE_WINDOWS
  return WSAGetLastError();
#else
  return errno;
#endif
}

const char* socket_last_error_string() {
#if CONFIG_USE_WINDOWS
  static char buf[128];
  int err = WSAGetLastError();
  snprintf(buf, sizeof(buf), "wsa error %d", err);
  return buf;
#else
  return strerror(errno);
#endif
}

int socket_global_init() {
#if CONFIG_USE_WINDOWS
  WSADATA wsa_data;
  WORD version = MAKEWORD(2, 2);
  int ret = WSAStartup(version, &wsa_data);
  if (ret != 0) {
    LOGE("WSAStartup failed: %d", ret);
    return -1;
  }
#endif
  return 0;
}

void socket_global_deinit() {
#if CONFIG_USE_WINDOWS
  WSACleanup();
#endif
}

int udp_socket_add_multicast_group(UdpSocket* udp_socket, Address* mcast_addr) {
  int ret = 0;
  struct ip_mreq imreq = {0};
  struct in_addr iaddr = {0};

  // IPV4 only
  imreq.imr_multiaddr.s_addr = mcast_addr->sin.sin_addr.s_addr;
  imreq.imr_interface.s_addr = INADDR_ANY;

  if ((ret = setsockopt(udp_socket->fd, IPPROTO_IP, IP_MULTICAST_IF, (const char*)&iaddr, sizeof(struct in_addr))) < 0) {
    LOGE("Failed to set IP_MULTICAST_IF: %d", ret);
    return ret;
  }

  if ((ret = setsockopt(udp_socket->fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char*)&imreq, sizeof(imreq))) < 0) {
    LOGE("Failed to set IP_ADD_MEMBERSHIP: %d errno=%d", ret, socket_last_error());
    return ret;
  }

  return 0;
}

int udp_socket_open(UdpSocket* udp_socket, int family, int port) {
  int ret;
  int reuse = 1;
  struct sockaddr* sa;
  socklen_t sock_len;

  udp_socket->fd = SOCKET_INVALID;
  udp_socket->bind_addr.family = family;
  switch (family) {
    case AF_INET6:
      udp_socket->fd = socket(AF_INET6, SOCK_DGRAM, 0);
      udp_socket->bind_addr.sin6.sin6_family = AF_INET6;
      udp_socket->bind_addr.sin6.sin6_port = htons(port);
      udp_socket->bind_addr.sin6.sin6_addr = in6addr_any;
      udp_socket->bind_addr.port = ntohs(udp_socket->bind_addr.sin6.sin6_port);
      sa = (struct sockaddr*)&udp_socket->bind_addr.sin6;
      sock_len = sizeof(struct sockaddr_in6);
      break;
    case AF_INET:
    default:
      udp_socket->fd = socket(AF_INET, SOCK_DGRAM, 0);
      udp_socket->bind_addr.sin.sin_family = AF_INET;
      udp_socket->bind_addr.sin.sin_port = htons(port);
      udp_socket->bind_addr.sin.sin_addr.s_addr = htonl(INADDR_ANY);
      udp_socket->bind_addr.port = ntohs(udp_socket->bind_addr.sin.sin_port);
      sa = (struct sockaddr*)&udp_socket->bind_addr.sin;
      sock_len = sizeof(struct sockaddr_in);
      break;
  }

  if (!SOCKET_IS_VALID(udp_socket->fd)) {
    LOGE("Failed to create socket");
    return -1;
  }

  /*
   * Windows 的 UDP socket 默认会对 ICMP port-unreachable 报错：对端不在
   * (NAT 映射过期、浏览器侧 socket 已关闭等) 时，下一次 recvfrom 返回
   * WSAECONNRESET(10054)，把一次本应“无数据”的读取变成错误。
   *
   * 对 ICE 的后果很严重：select() 因这个挂起的错误报告可读，随后的
   * recvfrom 却返回 10054 而不是真正等在那里的 STUN 应答，应答就此丢失；
   * 15 秒后 keepalive 超时，连接被判定关闭。
   *
   * SIO_UDP_CONNRESET 是微软为此提供的开关，关掉它之后 UDP socket 不再
   * 因为 ICMP 错误而失败，行为与 POSIX 一致。
   */
#if CONFIG_USE_WINDOWS
  {
    BOOL report_conn_reset = FALSE;
    DWORD bytes_returned = 0;
    if (WSAIoctl(udp_socket->fd, SIO_UDP_CONNRESET, &report_conn_reset,
                 sizeof(report_conn_reset), NULL, 0, &bytes_returned, NULL, NULL) ==
        SOCKET_ERROR) {
      LOGW("SIO_UDP_CONNRESET failed: %s (ignore)", socket_last_error_string());
    }
  }
#endif

  do {
    if ((ret = setsockopt(udp_socket->fd, SOL_SOCKET, SO_REUSEADDR, (const char*)&reuse, sizeof(reuse))) < 0) {
      LOGW("reuse failed. ignore");
    }

    if ((ret = bind(udp_socket->fd, sa, sock_len)) < 0) {
      LOGE("Failed to bind socket: %d", ret);
      break;
    }

    if (getsockname(udp_socket->fd, sa, &sock_len) < 0) {
      LOGE("Get socket info failed");
      break;
    }
  } while (0);

  if (ret < 0) {
    udp_socket_close(udp_socket);
    return -1;
  }

  switch (udp_socket->bind_addr.family) {
    case AF_INET6:
      udp_socket->bind_addr.port = ntohs(udp_socket->bind_addr.sin6.sin6_port);
      break;
    case AF_INET:
    default:
      udp_socket->bind_addr.port = ntohs(udp_socket->bind_addr.sin.sin_port);
      break;
  }

  return 0;
}

void udp_socket_close(UdpSocket* udp_socket) {
  if (SOCKET_IS_VALID(udp_socket->fd)) {
    socket_close_handle(udp_socket->fd);
    udp_socket->fd = SOCKET_INVALID;
  }
}

int udp_socket_sendto(UdpSocket* udp_socket, Address* addr, const uint8_t* buf, int len) {
  struct sockaddr* sa;
  socklen_t sock_len;
  int ret = -1;

  if (!SOCKET_IS_VALID(udp_socket->fd)) {
    LOGE("sendto before socket init");
    return -1;
  }

  switch (addr->family) {
    case AF_INET6:
      addr->sin6.sin6_family = AF_INET6;
      sa = (struct sockaddr*)&addr->sin6;
      sock_len = sizeof(struct sockaddr_in6);
      break;
    case AF_INET:
    default:
      addr->sin.sin_family = AF_INET;
      sa = (struct sockaddr*)&addr->sin;
      sock_len = sizeof(struct sockaddr_in);
      break;
  }

  if ((ret = sendto(udp_socket->fd, (const char*)buf, len, 0, sa, sock_len)) < 0) {
    LOGE("Failed to sendto: %s", socket_last_error_string());
    return -1;
  }

  return ret;
}

int udp_socket_recvfrom(UdpSocket* udp_socket, Address* addr, uint8_t* buf, int len) {
  struct sockaddr_in6 sin6;
  struct sockaddr_in sin;
  struct sockaddr* sa;
  socklen_t sock_len;
  int ret;

  if (!SOCKET_IS_VALID(udp_socket->fd)) {
    LOGE("recvfrom before socket init");
    return -1;
  }

  memset(&sin6, 0, sizeof(sin6));
  memset(&sin, 0, sizeof(sin));
  switch (udp_socket->bind_addr.family) {
    case AF_INET6:
      sin6.sin6_family = AF_INET6;
      sa = (struct sockaddr*)&sin6;
      sock_len = sizeof(struct sockaddr_in6);
      break;
    case AF_INET:
    default:
      sin.sin_family = AF_INET;
      sa = (struct sockaddr*)&sin;
      sock_len = sizeof(struct sockaddr_in);
      break;
  }

  if ((ret = recvfrom(udp_socket->fd, (char*)buf, len, 0, sa, &sock_len)) < 0) {
#if CONFIG_USE_WINDOWS
    /*
     * 兜底：即使 SIO_UDP_CONNRESET 没关成功，也不要把 ICMP 引起的
     * 10054 当成致命错误。它只是内核转达“上一次发送的对端不可达”，
     * 本次没有任何数据，按“无数据”返回 0 即可，让上层去 select 下一次。
     *
     * 注意这里不能再循环重试 recvfrom：socket 是阻塞的，而这个错误正是
     * select 报告可读的原因，重试会一直阻塞在读上，把整个 loop 卡死。
     */
    if (socket_last_error() == WSAECONNRESET) {
      return 0;
    }
#endif
    LOGE("Failed to recvfrom: %s", socket_last_error_string());
    return -1;
  }

  if (addr) {
    switch (udp_socket->bind_addr.family) {
      case AF_INET6:
        addr->family = AF_INET6;
        addr->port = ntohs(sin6.sin6_port);
        memcpy(&addr->sin6, &sin6, sizeof(struct sockaddr_in6));
        break;
      case AF_INET:
      default:
        addr->family = AF_INET;
        addr->port = ntohs(sin.sin_port);
        memcpy(&addr->sin, &sin, sizeof(struct sockaddr_in));
        break;
    }
  }

  return ret;
}

int tcp_socket_open(TcpSocket* tcp_socket, int family) {
  tcp_socket->bind_addr.family = family;
  switch (family) {
    case AF_INET6:
      tcp_socket->fd = socket(AF_INET6, SOCK_STREAM, 0);
      break;
    case AF_INET:
    default:
      tcp_socket->fd = socket(AF_INET, SOCK_STREAM, 0);
      break;
  }

  if (!SOCKET_IS_VALID(tcp_socket->fd)) {
    LOGE("Failed to create socket");
    return -1;
  }
  return 0;
}

int tcp_socket_connect(TcpSocket* tcp_socket, Address* addr) {
  char addr_string[ADDRSTRLEN];
  int ret;
  struct sockaddr* sa;
  socklen_t sock_len;

  if (!SOCKET_IS_VALID(tcp_socket->fd)) {
    LOGE("Connect before socket init");
    return -1;
  }

  switch (addr->family) {
    case AF_INET6:
      addr->sin6.sin6_family = AF_INET6;
      sa = (struct sockaddr*)&addr->sin6;
      sock_len = sizeof(struct sockaddr_in6);
      break;
    case AF_INET:
    default:
      addr->sin.sin_family = AF_INET;
      sa = (struct sockaddr*)&addr->sin;
      sock_len = sizeof(struct sockaddr_in);
      break;
  }

  addr_to_string(addr, addr_string, sizeof(addr_string));
  LOGI("Connecting to server: %s:%d", addr_string, addr->port);
  if ((ret = connect(tcp_socket->fd, sa, sock_len)) < 0) {
    LOGE("Failed to connect to server: %s", socket_last_error_string());
    return -1;
  }

  LOGI("Server is connected");
  return 0;
}

void tcp_socket_close(TcpSocket* tcp_socket) {
  if (SOCKET_IS_VALID(tcp_socket->fd)) {
    socket_close_handle(tcp_socket->fd);
    tcp_socket->fd = SOCKET_INVALID;
  }
}

int tcp_socket_send(TcpSocket* tcp_socket, const uint8_t* buf, int len) {
  int ret;

  if (!SOCKET_IS_VALID(tcp_socket->fd)) {
    LOGE("sendto before socket init");
    return -1;
  }

  ret = send(tcp_socket->fd, (const char*)buf, len, 0);
  if (ret < 0) {
    LOGE("Failed to send: %s", socket_last_error_string());
    return -1;
  }
  return ret;
}

int tcp_socket_recv(TcpSocket* tcp_socket, uint8_t* buf, int len) {
  int ret;

  if (!SOCKET_IS_VALID(tcp_socket->fd)) {
    LOGE("recvfrom before socket init");
    return -1;
  }

  ret = recv(tcp_socket->fd, (char*)buf, len, 0);
  if (ret < 0) {
    LOGE("Failed to recv: %s", socket_last_error_string());
    return -1;
  }
  return ret;
}
