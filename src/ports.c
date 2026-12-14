#include <errno.h>
#include <string.h>

#include "config.h"
#include "ports.h"

#if CONFIG_USE_LWIP
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#include "lwip/ip_addr.h"
#include "lwip/netdb.h"
#include "lwip/netif.h"
#include "lwip/sys.h"
#elif CONFIG_USE_ZEPHYR
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#include <zephyr/net/net_if.h>
#include <zephyr/posix/netdb.h>
#elif CONFIG_USE_WINDOWS
/*
 * ports.h pulls in address.h, which brings in winsock2.h/ws2tcpip.h/windows.h.
 * iphlpapi.h depends on the Windows base types declared there, so it must come
 * after ports.h rather than alongside the other platform headers.
 */
#include <iphlpapi.h>
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ws2_32.lib")
#else
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <sys/ioctl.h>
#endif

#include "utils.h"

int ports_get_host_addr(Address* addr, const char* iface_prefix) {
  int ret = 0;

#if CONFIG_USE_LWIP
  struct netif* netif;
  int i;
  for (netif = netif_list; netif != NULL; netif = netif->next) {
    switch (addr->family) {
      case AF_INET6:
        for (i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++) {
          if (!ip6_addr_isany(netif_ip6_addr(netif, i))) {
            memcpy(&addr->sin6.sin6_addr, netif_ip6_addr(netif, i), 16);
            ret = 1;
            break;
          }
        }
        break;
      case AF_INET:
      default:
        if (!ip_addr_isany(&netif->ip_addr)) {
          memcpy(&addr->sin.sin_addr, &netif->ip_addr.u_addr.ip4, 4);
          ret = 1;
        }
        break;
    }

    if (ret) {
      break;
    }
  }
#elif CONFIG_USE_ZEPHYR
  struct net_if* iface;
  struct in_addr* ifaddr;
  uint16_t port;

  ARG_UNUSED(iface_prefix);
  port = addr->port;
  iface = net_if_get_default();
  if (iface == NULL) {
    LOGE("No default network interface");
    return 0;
  }

  ifaddr = net_if_ipv4_get_global_addr(iface, NET_ADDR_PREFERRED);
  if (ifaddr == NULL) {
    LOGE("No global IPv4 address on default interface");
    return 0;
  }

  addr_set_family(addr, AF_INET);
  addr_set_port(addr, port);
  addr->sin.sin_addr = *ifaddr;
  ret = 1;
#elif CONFIG_USE_WINDOWS
  /*
   * Enumerate adapters with GetAdaptersAddresses. The selection rules mirror the
   * POSIX branch: honour an explicit interface prefix, otherwise take the first
   * adapter that is up and is not a loopback, and skip addresses without a
   * usable unicast entry.
   */
  ULONG size = 0;
  ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  IP_ADAPTER_ADDRESSES* adapters = NULL;
  IP_ADAPTER_ADDRESSES* adapter;
  ULONG status;
  uint16_t port = addr->port;
  int attempts;

  for (attempts = 0; attempts < 3; attempts++) {
    status = GetAdaptersAddresses(AF_UNSPEC, flags, NULL, NULL, &size);
    if (status != ERROR_BUFFER_OVERFLOW) {
      LOGE("GetAdaptersAddresses size query failed: %lu", (unsigned long)status);
      return -1;
    }

    adapters = (IP_ADAPTER_ADDRESSES*)malloc(size);
    if (adapters == NULL) {
      LOGE("Failed to allocate adapter list");
      return -1;
    }

    status = GetAdaptersAddresses(AF_UNSPEC, flags, NULL, adapters, &size);
    if (status == NO_ERROR) {
      break;
    }

    free(adapters);
    adapters = NULL;
    if (status != ERROR_BUFFER_OVERFLOW) {
      LOGE("GetAdaptersAddresses failed: %lu", (unsigned long)status);
      return -1;
    }
  }

  if (adapters == NULL) {
    LOGE("GetAdaptersAddresses failed after retries");
    return -1;
  }

  for (adapter = adapters; adapter != NULL && ret == 0; adapter = adapter->Next) {
    IP_ADAPTER_UNICAST_ADDRESS* unicast;

    if (adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) {
      continue;
    }

    if (adapter->OperStatus != IfOperStatusUp) {
      continue;
    }

    if (iface_prefix && strlen(iface_prefix) > 0) {
      char friendly[256];
      size_t i;
      if (WideCharToMultiByte(CP_UTF8, 0, adapter->FriendlyName, -1, friendly, sizeof(friendly), NULL, NULL) <= 0) {
        continue;
      }
      for (i = 0; friendly[i]; i++) {
        friendly[i] = (char)tolower((unsigned char)friendly[i]);
      }
      if (strncmp(friendly, iface_prefix, strlen(iface_prefix)) != 0) {
        continue;
      }
    }

    for (unicast = adapter->FirstUnicastAddress; unicast != NULL; unicast = unicast->Next) {
      if (unicast->Address.lpSockaddr == NULL) {
        continue;
      }

      if (unicast->Address.lpSockaddr->sa_family != addr->family) {
        continue;
      }

      switch (unicast->Address.lpSockaddr->sa_family) {
        case AF_INET6:
          memcpy(&addr->sin6, unicast->Address.lpSockaddr, sizeof(struct sockaddr_in6));
          addr_set_port(addr, port);
          ret = 1;
          break;
        case AF_INET:
        default:
          memcpy(&addr->sin, unicast->Address.lpSockaddr, sizeof(struct sockaddr_in));
          addr_set_port(addr, port);
          ret = 1;
          break;
      }

      if (ret) {
        break;
      }
    }
  }

  free(adapters);
#else

  struct ifaddrs *ifaddr, *ifa;

  if (getifaddrs(&ifaddr) == -1) {
    LOGE("getifaddrs failed: %s", strerror(errno));
    return -1;
  }

  for (ifa = ifaddr; ifa != NULL; ifa = ifa->ifa_next) {
    if (ifa->ifa_addr == NULL) {
      continue;
    }

    if (ifa->ifa_addr->sa_family != addr->family) {
      continue;
    }

    if (iface_prefix && strlen(iface_prefix) > 0) {
      if (strncmp(ifa->ifa_name, iface_prefix, strlen(iface_prefix)) != 0) {
        continue;
      }

    } else {
      if ((ifa->ifa_flags & IFF_UP) == 0) {
        continue;
      }

      if ((ifa->ifa_flags & IFF_RUNNING) == 0) {
        continue;
      }

      if ((ifa->ifa_flags & IFF_LOOPBACK) == IFF_LOOPBACK) {
        continue;
      }
    }

    switch (ifa->ifa_addr->sa_family) {
      case AF_INET6:
        memcpy(&addr->sin6, ifa->ifa_addr, sizeof(struct sockaddr_in6));
        break;
      case AF_INET:
      default:
        memcpy(&addr->sin, ifa->ifa_addr, sizeof(struct sockaddr_in));
        break;
    }
    ret = 1;
    break;
  }
  freeifaddrs(ifaddr);
#endif
  return ret;
}

int ports_resolve_addr(const char* host, Address* addr) {
  char addr_string[ADDRSTRLEN];
  int ret = -1;
  struct addrinfo hints, *res, *p;
  int status;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  if ((status = getaddrinfo(host, NULL, &hints, &res)) != 0) {
    LOGE("getaddrinfo error: %d\n", status);
    return ret;
  }

  // TODO: Support for IPv6
  addr_set_family(addr, AF_INET);
  for (p = res; p != NULL; p = p->ai_next) {
    if (p->ai_family == addr->family) {
      switch (addr->family) {
        case AF_INET6:
          memcpy(&addr->sin6, p->ai_addr, sizeof(struct sockaddr_in6));
          break;
        case AF_INET:
        default:
          memcpy(&addr->sin, p->ai_addr, sizeof(struct sockaddr_in));
          break;
      }
      ret = 0;
    }
  }

  addr_to_string(addr, addr_string, sizeof(addr_string));
  LOGI("Resolved %s -> %s", host, addr_string);
  freeaddrinfo(res);
  return ret;
}

uint32_t ports_get_epoch_time() {
#if CONFIG_USE_WINDOWS
  /*
   * Full epoch milliseconds overflow uint32_t, but every consumer only uses
   * differences (binding request deadlines, keepalive intervals), so a monotonic
   * millisecond clock is equivalent and avoids the 2038 wrap of time_t seconds.
   */
  static LARGE_INTEGER frequency;
  static int initialized = 0;
  LARGE_INTEGER counter;

  if (!initialized) {
    QueryPerformanceFrequency(&frequency);
    initialized = 1;
  }

  QueryPerformanceCounter(&counter);
  return (uint32_t)((counter.QuadPart * 1000) / frequency.QuadPart);
#else
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return (uint32_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
#endif
}

void ports_sleep_ms(int ms) {
#if CONFIG_USE_LWIP
  sys_msleep(ms);
#elif CONFIG_USE_WINDOWS
  Sleep((DWORD)ms);
#else
  usleep(ms * 1000);
#endif
}
