// The co-op link (coop_net.h): one UDP socket, two players. Never blocks: the game's thread sends and reads it once a
// frame. Datagrams from anyone but the partner are dropped; the host takes the first player whose hello has the right
// magic and version as its partner, until that one has been silent for a while.
//
// For now only between two copies on one computer (127.0.0.1): the prototype has no join code, encryption or consent.
#include <chrono>
#include <cstdio>
#include <cstring>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using HostSock = SOCKET;
static const HostSock NoSock = INVALID_SOCKET;
#define host_close closesocket
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using HostSock = int;
static const HostSock NoSock = -1;
#define host_close close
#endif
#include "coop_net.h"

namespace {

constexpr double Silent = 5;   // seconds without a datagram: the partner is gone

HostSock sock = NoSock;
bool hosting = false, linked = false;
sockaddr_in peer{};
double heard = 0;

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

bool Same(const sockaddr_in& a, const sockaddr_in& b) { return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port; }

bool Ours(const unsigned char* data, int size) {
    return size >= static_cast<int>(sizeof(CoopHeader)) && std::memcmp(data, CoopMagic, 4) == 0 && data[4] == CoopVersion;
}

}   // namespace

bool coop_net_open(bool host, int port) {
    coop_net_close();
    if (port <= 0 || port > 65535) return false;
#ifdef _WIN32
    static const bool started = [] { WSADATA data; return WSAStartup(MAKEWORD(2, 2), &data) == 0; }();
    if (!started) return false;
#endif
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock == NoSock) return false;
    sockaddr_in here{};
    here.sin_family = AF_INET;
    here.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    here.sin_port = htons(static_cast<unsigned short>(host ? port : 0));
    if (bind(sock, reinterpret_cast<sockaddr*>(&here), sizeof here) != 0) {
        std::fprintf(stderr, "coop: port %d is taken\n", port);
        coop_net_close();
        return false;
    }
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket(sock, FIONBIO, &on);
    // (a datagram to a port nobody has open makes the next reads fail with WSAECONNRESET: not for this socket)
    BOOL off = FALSE;
    DWORD got = 0;
    WSAIoctl(sock, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, nullptr, 0, &got, nullptr, nullptr);
#else
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
    fcntl(sock, F_SETFD, FD_CLOEXEC);
#endif
    hosting = host;
    if (!host) {
        peer = {};
        peer.sin_family = AF_INET;
        peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        peer.sin_port = htons(static_cast<unsigned short>(port));
    }
    std::fprintf(stderr, "coop: %s port %d on this computer\n", host ? "waiting for a partner on" : "joining", port);
    return true;
}

void coop_net_close() {
    if (sock != NoSock) host_close(sock);
    sock = NoSock;
    linked = false;
}

bool coop_net_linked() {
    if (linked && Now() - heard > Silent) {
        linked = false;
        std::fprintf(stderr, "coop: the partner is gone (nothing heard for %.0f s)\n", Silent);
    }
    return linked;
}

void coop_net_send(const void* data, int size) {
    if (sock == NoSock || (hosting && !linked)) return;
    sendto(sock, static_cast<const char*>(data), size, 0, reinterpret_cast<const sockaddr*>(&peer), sizeof peer);
}

int coop_net_receive(void* data, int size) {
    if (sock == NoSock) return 0;
    for (int tries = 0; tries < 64; ++tries) {   // (a flood of strangers' datagrams does not hold the frame)
        sockaddr_in from{};
        socklen_t length = sizeof from;
        const int got = static_cast<int>(recvfrom(sock, static_cast<char*>(data), size, 0, reinterpret_cast<sockaddr*>(&from), &length));
        if (got <= 0) return 0;
        if (!Ours(static_cast<const unsigned char*>(data), got)) continue;
        if (hosting && !linked) peer = from;
        else if (!Same(from, peer)) continue;
        if (!linked) std::fprintf(stderr, "coop: linked with a partner\n");
        linked = true;
        heard = Now();
        return got;
    }
    return 0;
}
