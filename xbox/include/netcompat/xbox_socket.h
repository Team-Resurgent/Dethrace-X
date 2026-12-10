/* xbox_socket.h -- the BSD socket names upstream's pc-all/allnet.c uses (its non-Windows branch), on the Xbox's
 * winsock (libxnet) through xbox_socket.c. The game's code can't include <xtl.h> next to its own headers, so the
 * types are declared here with winsock's layouts and the calls go to small wrappers. Reached through the
 * sys/socket.h, netinet/in.h and arpa/inet.h beside this file (tools/build.py adds this folder for allnet.c only). */
#ifndef XBOX_SOCKET_H
#define XBOX_SOCKET_H

typedef int socklen_t;

struct in_addr {
    unsigned long s_addr;
};

struct sockaddr {
    unsigned short sa_family;
    char sa_data[14];
};

struct sockaddr_in {
    short sin_family;
    unsigned short sin_port;
    struct in_addr sin_addr;
    char sin_zero[8];
};

struct linger {
    unsigned short l_onoff;
    unsigned short l_linger;
};

#define AF_INET 2
#define SOCK_DGRAM 2
#define SOL_SOCKET 0xffff
#define SO_BROADCAST 0x0020
#define SO_LINGER 0x0080
#define INADDR_ANY 0x00000000UL
#define INADDR_LOOPBACK 0x7f000001UL
#define INADDR_BROADCAST 0xffffffffUL

static inline unsigned short xbx_swap16(unsigned short v) {
    return (unsigned short)((v >> 8) | (v << 8));
}

static inline unsigned long xbx_swap32(unsigned long v) {
    return (v >> 24) | ((v >> 8) & 0xff00UL) | ((v << 8) & 0xff0000UL) | (v << 24);
}

#define htons(v) xbx_swap16((unsigned short)(v))
#define ntohs(v) xbx_swap16((unsigned short)(v))
#define htonl(v) xbx_swap32((unsigned long)(v))
#define ntohl(v) xbx_swap32((unsigned long)(v))

/* -1 on failure, as BSD sockets (winsock's INVALID_SOCKET / SOCKET_ERROR) */
int xbx_net_socket(int af, int type, int protocol);
int xbx_net_bind(int s, const struct sockaddr* addr, int len);
int xbx_net_setsockopt(int s, int level, int name, const void* value, int len);
int xbx_net_sendto(int s, const void* buf, int len, int flags, const struct sockaddr* to, int tolen);
int xbx_net_recvfrom(int s, void* buf, int len, int flags, struct sockaddr* from, socklen_t* fromlen);
int xbx_net_gethostname(char* name, int len);
const char* xbx_net_inet_ntop(int af, const void* src, char* dst, socklen_t size);

#define socket xbx_net_socket
#define bind xbx_net_bind
#define setsockopt xbx_net_setsockopt
#define sendto xbx_net_sendto
#define recvfrom xbx_net_recvfrom
#define gethostname xbx_net_gethostname
#define inet_ntop xbx_net_inet_ntop

#endif
