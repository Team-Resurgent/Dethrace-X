/* xbox_socket.c -- network play on the Xbox's winsock (libxnet): the harness's socket calls (harness/os.h) and the
 * BSD names upstream's pc-all/allnet.c uses (netcompat/xbox_socket.h). allnet.c is the game's network layer on UDP
 * port 12286: a host answers broadcast "who's there" messages, so games on the same network find each other with
 * no address to type, as System Link does. XNet is started with its security off (plain UDP, as homebrew does),
 * the first time a network game is opened, from the console's own network settings. */
/* XBX_NO_REDIRECT: given for all of xbox/src by tools/build.py (the header is force-included before this file) */
#include "xbox_dethrace.h"

#include "harness/os.h"

#include <xtl.h>
#include <winsockx.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static int sStarted;     /* 1 = XNet and winsock started, -1 = failed */
static IN_ADDR sAddress; /* this console's address, once it has one */
static int sHaveAddress;

/* start XNet and wait (up to 10 s) for an address; 1 if the console has one */
static int net_start(void) {
    XNetStartupParams xnsp;
    WSADATA wsa;
    XNADDR xna;
    DWORD got;
    int waited;

    if (sStarted != 0) {
        return sHaveAddress;
    }
    memset(&xnsp, 0, sizeof(xnsp));
    xnsp.cfgSizeOfStruct = sizeof(XNetStartupParams);
    xnsp.cfgFlags = XNET_STARTUP_BYPASS_SECURITY;
    if (XNetStartup(&xnsp) != 0 || WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        xbx_log("dethrace-x: network didn't start\n");
        sStarted = -1;
        return 0;
    }
    sStarted = 1;
    for (waited = 0;; waited += 100) {
        got = XNetGetTitleXnAddr(&xna);
        if (got != XNET_GET_XNADDR_PENDING) {
            break;
        }
        /* no cable: no address will come */
        if (waited >= 10000 || (waited >= 1000 && XNetGetEthernetLinkStatus() == 0)) {
            break;
        }
        Sleep(100);
    }
    if (got == XNET_GET_XNADDR_PENDING || (got & XNET_GET_XNADDR_NONE) || xna.ina.s_addr == 0) {
        xbx_log("dethrace-x: no network address (link %lu)\n", (unsigned long)XNetGetEthernetLinkStatus());
        return 0;
    }
    sAddress = xna.ina;
    sHaveAddress = 1;
    xbx_log("dethrace-x: network address %d.%d.%d.%d\n", sAddress.S_un.S_un_b.s_b1, sAddress.S_un.S_un_b.s_b2,
        sAddress.S_un.S_un_b.s_b3, sAddress.S_un.S_un_b.s_b4);
    return 1;
}

/* ---------------------------------------------------------------- harness/os.h */

int OS_GetAdapterAddress(char* name, void* pSockaddr_in) {
    (void)name;
    if (!net_start()) {
        return 0;
    }
    ((SOCKADDR_IN*)pSockaddr_in)->sin_addr = sAddress;
    return 1;
}

int OS_InitSockets(void) {
    net_start();
    return sStarted == 1 ? 0 : -1;
}

/* XNet stays up once started: starting it again costs another wait for an address */
void OS_CleanupSockets(void) {
}

/* allnet.c compares this with errno.h's EWOULDBLOCK */
int OS_GetLastSocketError(void) {
    int e = WSAGetLastError();

    return e == WSAEWOULDBLOCK ? EWOULDBLOCK : e;
}

int OS_SetSocketNonBlocking(int socket) {
    u_long on = 1;

    return ioctlsocket((SOCKET)socket, FIONBIO, &on) == 0 ? 0 : -1;
}

int OS_CloseSocket(int socket) {
    return closesocket((SOCKET)socket);
}

/* ---------------------------------------------------------------- the BSD names (netcompat/xbox_socket.h) */

int xbx_net_socket(int af, int type, int protocol) {
    SOCKET s = socket(af, type, protocol);

    return s == INVALID_SOCKET ? -1 : (int)s;
}

int xbx_net_bind(int s, const struct sockaddr* addr, int len) {
    return bind((SOCKET)s, addr, len) == SOCKET_ERROR ? -1 : 0;
}

int xbx_net_setsockopt(int s, int level, int name, const void* value, int len) {
    return setsockopt((SOCKET)s, level, name, (const char*)value, len) == SOCKET_ERROR ? -1 : 0;
}

int xbx_net_sendto(int s, const void* buf, int len, int flags, const struct sockaddr* to, int tolen) {
    int n = sendto((SOCKET)s, (const char*)buf, len, flags, to, tolen);

    return n == SOCKET_ERROR ? -1 : n;
}

int xbx_net_recvfrom(int s, void* buf, int len, int flags, struct sockaddr* from, int* fromlen) {
    int n = recvfrom((SOCKET)s, (char*)buf, len, flags, from, fromlen);

    return n == SOCKET_ERROR ? -1 : n;
}

/* the player's name the game offers first: no host name on the Xbox, so "Xbox" and the address's last number */
int xbx_net_gethostname(char* name, int len) {
    char text[16];

    if (sHaveAddress) {
        sprintf(text, "Xbox %d", sAddress.S_un.S_un_b.s_b4);
    } else {
        strcpy(text, "Xbox");
    }
    if (len <= 0) {
        return -1;
    }
    strncpy(name, text, len - 1);
    name[len - 1] = '\0';
    return 0;
}

const char* xbx_net_inet_ntop(int af, const void* src, char* dst, int size) {
    const unsigned char* b = (const unsigned char*)src;
    char text[16];

    (void)af;
    sprintf(text, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    if (size <= 0) {
        return NULL;
    }
    strncpy(dst, text, size - 1);
    dst[size - 1] = '\0';
    return dst;
}
