// lan.h - LAN party helpers. A server started with --lan answers "who is out there?" broadcasts on UDP port 27959, and the Multiplayer screen
// has a "Find LAN games" button that sends one and lists what answers, so nobody has to type an IP address. It only exists on --lan servers
// (a normal/internet server never opens this port). Replies are small (28 bytes) and rate-limited.
// Packets: request  "SSL?" + protocol version (5 bytes).   reply  "SSL1" + protocol u8 + game port u16 + players u8 + slots u8 + password-needed u8 + name (16 bytes).
#ifndef LAN_H
#define LAN_H
#ifndef _WIN32
#include <ifaddrs.h>
#include <net/if.h>
#endif
#define LAN_PORT 27959
#define LAN_MAX 8
typedef struct { char ip[24]; int port, humans, slots, proto; bool pw; char name[17]; } LanGame;
static LanGame lanGames[LAN_MAX]; static int lanN = 0;
static ENetSocket lanSock = ENET_SOCKET_NULL;                    // client: the scanner's socket; server: the listener (never both in one process)
static double lanScanStart = -100.0; static int lanSent = 0;     // client: when the current scan began, how many request rounds went out

static void lanSendRequest(const uint8_t proto) {                // to the limited broadcast address and, where we can list them, every interface's own broadcast address
    uint8_t pkt[5] = {'S', 'S', 'L', '?', proto};
    ENetBuffer b; b.data = pkt; b.dataLength = sizeof pkt;
    ENetAddress a; a.port = LAN_PORT; a.host = ENET_HOST_BROADCAST;
    enet_socket_send(lanSock, &a, &b, 1);
#ifndef _WIN32
    struct ifaddrs *ifs = NULL;
    if (getifaddrs(&ifs) == 0) {
        for (struct ifaddrs *i = ifs; i; i = i->ifa_next)
            if (i->ifa_broadaddr && i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_BROADCAST) && (i->ifa_flags & IFF_UP)) {
                a.host = ((struct sockaddr_in *)i->ifa_broadaddr)->sin_addr.s_addr; enet_socket_send(lanSock, &a, &b, 1);
            }
        freeifaddrs(ifs);
    }
#endif
}
static void lanScan(double now, uint8_t proto) {                 // client: start (or restart) a scan; results arrive over the next ~2 s via lanPoll
    if (lanSock == ENET_SOCKET_NULL) {
        lanSock = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
        if (lanSock == ENET_SOCKET_NULL) return;
        enet_socket_set_option(lanSock, ENET_SOCKOPT_NONBLOCK, 1); enet_socket_set_option(lanSock, ENET_SOCKOPT_BROADCAST, 1);
    }
    lanN = 0; lanScanStart = now; lanSent = 1; lanSendRequest(proto);
}
static bool lanScanning(double now) { return lanSock != ENET_SOCKET_NULL && now - lanScanStart < 2.0; }
static void lanPoll(double now, uint8_t proto) {                 // client: collect replies (and re-send the request twice: UDP broadcasts do get lost)
    if (lanSock == ENET_SOCKET_NULL) return;
    if (lanScanning(now) && lanSent < 3 && now - lanScanStart > 0.7 * lanSent) { lanSent++; lanSendRequest(proto); }
    for (int k = 0; k < 32; k++) {
        uint8_t pkt[64]; ENetBuffer b; b.data = pkt; b.dataLength = sizeof pkt; ENetAddress from;
        int n = enet_socket_receive(lanSock, &from, &b, 1);
        if (n <= 0) break;
        if (n < 28 || memcmp(pkt, "SSL1", 4) != 0) continue;
        LanGame g; memset(&g, 0, sizeof g);
        if (enet_address_get_host_ip(&from, g.ip, sizeof g.ip) != 0) continue;
        g.proto = pkt[4]; g.port = pkt[5] | pkt[6] << 8; g.humans = pkt[7]; g.slots = pkt[8]; g.pw = pkt[9] != 0;
        for (int q = 0; q < 16 && pkt[10 + q] >= 32 && pkt[10 + q] < 127; q++) g.name[q] = (char)pkt[10 + q];
        if (g.port < 1 || g.slots < 1 || g.slots > 32) continue;
        int at = -1; for (int i = 0; i < lanN; i++) if (!strcmp(lanGames[i].ip, g.ip) && lanGames[i].port == g.port) at = i;
        if (at < 0 && lanN < LAN_MAX) at = lanN++;
        if (at >= 0) lanGames[at] = g;
    }
}

// ---- server side
static bool lanServerOpen(void) {
    lanSock = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
    if (lanSock == ENET_SOCKET_NULL) return false;
    ENetAddress a; a.host = ENET_HOST_ANY; a.port = LAN_PORT;
    enet_socket_set_option(lanSock, ENET_SOCKOPT_NONBLOCK, 1); enet_socket_set_option(lanSock, ENET_SOCKOPT_REUSEADDR, 1);
    if (enet_socket_bind(lanSock, &a) < 0) { enet_socket_destroy(lanSock); lanSock = ENET_SOCKET_NULL; return false; }
    return true;
}
static void lanServe(int gamePort, int humans, int slots, bool pw, const char *name) {    // answer any pending "who is out there?" packets (at most 20 answers a second)
    static enet_uint32 winStart = 0; static int answered = 0;
    if (lanSock == ENET_SOCKET_NULL) return;
    enet_uint32 now = enet_time_get(); if (now - winStart > 1000) { winStart = now; answered = 0; }
    for (int k = 0; k < 32; k++) {
        uint8_t pkt[32]; ENetBuffer b; b.data = pkt; b.dataLength = sizeof pkt; ENetAddress from;
        int n = enet_socket_receive(lanSock, &from, &b, 1);
        if (n <= 0) break;
        if (n != 5 || memcmp(pkt, "SSL?", 4) != 0 || answered >= 20) continue;
        answered++;
        uint8_t r[28]; memset(r, 0, sizeof r); memcpy(r, "SSL1", 4);
        r[4] = PROTO_VERSION; r[5] = (uint8_t)gamePort; r[6] = (uint8_t)(gamePort >> 8); r[7] = (uint8_t)humans; r[8] = (uint8_t)slots; r[9] = pw ? 1 : 0;
        for (int q = 0; q < 16 && name[q]; q++) r[10 + q] = (uint8_t)name[q];
        b.data = r; b.dataLength = sizeof r; enet_socket_send(lanSock, &from, &b, 1);
    }
}
static int lanLocalIPs(char out[][24], int max) {                // this computer's IPv4 addresses on real networks (to show the host what to tell people)
    int n = 0;
#ifndef _WIN32
    struct ifaddrs *ifs = NULL;
    if (getifaddrs(&ifs) == 0) {
        for (struct ifaddrs *i = ifs; i && n < max; i = i->ifa_next)
            if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET && (i->ifa_flags & IFF_UP) && !(i->ifa_flags & IFF_LOOPBACK)
                && strncmp(i->ifa_name, "docker", 6) && strncmp(i->ifa_name, "br-", 3) && strncmp(i->ifa_name, "veth", 4) && strncmp(i->ifa_name, "virbr", 5)) {      // (not container / VM bridges)
                ENetAddress a; a.host = ((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr; a.port = 0;
                if (enet_address_get_host_ip(&a, out[n], 24) == 0) n++;
            }
        freeifaddrs(ifs);
    }
#else
    char hn[256];
    if (gethostname(hn, sizeof hn) == 0) {
        struct hostent *he = gethostbyname(hn);
        if (he && he->h_addrtype == AF_INET)
            for (char **p = he->h_addr_list; *p && n < max; p++) { ENetAddress a; memcpy(&a.host, *p, 4); a.port = 0; if (enet_address_get_host_ip(&a, out[n], 24) == 0 && strncmp(out[n], "127.", 4)) n++; }
    }
#endif
    return n;
}
#endif
