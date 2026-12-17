// The co-op link (coop_net.h): one UDP socket, two players, on a thread of its own. Datagrams from anyone but the
// partner are dropped; the host takes the first player whose datagram has the right magic and version as its partner,
// until that one has been silent for a while or says goodbye.
//
// The messages go as one stream of bytes, each message with its length before it, in pieces. A piece carries how far its
// sender has the other's stream; what is not confirmed in time is sent again from there. Each side draws a session number
// when it opens the link: a new number is a partner whose game was started anew, and both streams begin again.
//
// For now only between two copies on one computer (127.0.0.1): the prototype has no join code, encryption or consent.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <thread>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
using HostSock = SOCKET;
static const HostSock NoSock = INVALID_SOCKET;
#define host_close closesocket
#define host_poll WSAPoll
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using HostSock = int;
static const HostSock NoSock = -1;
#define host_close close
#define host_poll poll
#endif
#include "coop_net.h"

namespace {

constexpr double Silent = 6;          // seconds without a datagram: the partner is gone
constexpr double KeepAlive = 0.1;     // a piece at least this often
constexpr double Again = 0.2;         // not confirmed for this long: sent again
constexpr std::size_t PieceSize = 1000, Window = 32 * PieceSize;   // a piece; what may be on its way
constexpr std::size_t LongestMessage = 8u << 20;

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::mutex lock;   // all below but the socket's reading
HostSock sock = NoSock;
std::thread* runner = nullptr;   // (a pointer: a program that ends without closing the link is no error)
std::atomic<bool> stopping{false};
bool hosting = false, have_peer = false;
sockaddr_in peer{};
double heard = -1e9;
std::uint32_t session = 0, partner = 0, number = 0;   // this side's, the other's (0: not known)
unsigned partners = 0;
bool told_gone = true;

std::string out;                  // the stream still to be confirmed; its first byte is at out_from
std::uint32_t out_from = 0, out_sent = 0;   // (offsets wrap around: only differences count)
double out_progress = 0, piece_sent = 0;
std::uint32_t in_next = 0;
std::map<std::uint32_t, std::string> early;   // pieces ahead of in_next
std::string in;                   // the stream so far, less the messages taken from it
std::deque<std::string> messages, states;

bool Same(const sockaddr_in& a, const sockaddr_in& b) { return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port; }

void Send(const void* data, int size) {
    if (sock == NoSock || !have_peer) return;
    sendto(sock, static_cast<const char*>(data), size, 0, reinterpret_cast<const sockaddr*>(&peer), sizeof peer);
}

CoopHeader Header(CoopKind kind, std::size_t size) {
    CoopHeader h{};
    std::memcpy(h.magic, CoopMagic, 4);
    h.version = CoopVersion;
    h.kind = kind;
    h.size = static_cast<std::uint16_t>(size);
    h.number = ++number;
    h.time_ms = static_cast<std::uint32_t>(static_cast<unsigned long long>(Now() * 1000));
    return h;
}

void SendPiece(std::uint32_t offset, const char* bytes, std::size_t size) {
    std::string data(sizeof(CoopPiece) + size, '\0');
    CoopPiece piece{};
    piece.header = Header(CoopStream, data.size());
    piece.session = session;
    piece.partner = partner;
    piece.offset = offset;
    piece.have = in_next;
    std::memcpy(data.data(), &piece, sizeof piece);
    if (size) std::memcpy(data.data() + sizeof piece, bytes, size);
    Send(data.data(), static_cast<int>(data.size()));
    piece_sent = Now();
}

void Restart() {   // a partner that is new, or whose game is
    out.clear(); out_from = out_sent = 0;
    in.clear(); in_next = 0; early.clear();
    messages.clear(); states.clear();
    ++partners;
}

void Gone(const char* how) {
    if (!told_gone) std::fprintf(stderr, "coop: the partner is gone (%s)\n", how);
    told_gone = true;
    if (hosting) have_peer = false;
}

// The messages that are whole
void TakeMessages() {
    for (;;) {
        std::uint32_t size = 0;
        if (in.size() < 4) return;
        std::memcpy(&size, in.data(), 4);
        if (size > LongestMessage) { in.clear(); partner = 0; return; }   // not one of ours: the link begins again
        if (in.size() < 4 + static_cast<std::size_t>(size)) return;
        messages.push_back(in.substr(4, size));
        in.erase(0, 4 + static_cast<std::size_t>(size));
    }
}

void Piece(const char* data, int size) {
    CoopPiece piece;
    if (size < static_cast<int>(sizeof piece)) return;
    std::memcpy(&piece, data, sizeof piece);
    if (piece.session == 0) return;
    if (piece.session != partner) {
        partner = piece.session;
        Restart();
        std::fprintf(stderr, "coop: linked with a partner\n");
    }
    if (piece.partner != session) { piece_sent = 0; return; }   // it does not know this side yet: told at once
    const std::uint32_t confirmed = piece.have - out_from;
    if (confirmed && confirmed <= out.size()) {
        out.erase(0, confirmed);
        out_from = piece.have;
        if (static_cast<std::int32_t>(out_sent - out_from) < 0) out_sent = out_from;
        out_progress = Now();
    }
    if (size == static_cast<int>(sizeof piece)) return;
    const std::int32_t ahead = static_cast<std::int32_t>(piece.offset - in_next);
    if (ahead >= 0 && ahead < static_cast<std::int32_t>(2 * Window) && early.size() < 128)
        early.emplace(piece.offset, std::string(data + sizeof piece, data + size));
    bool more = false;
    for (auto it = early.begin(); it != early.end();) {
        const std::int32_t from = static_cast<std::int32_t>(it->first - in_next);
        if (from == 0) { in += it->second; in_next += static_cast<std::uint32_t>(it->second.size()); early.erase(it); it = early.begin(); more = true; }
        else if (from < 0) it = early.erase(it);
        else ++it;
    }
    if (more) TakeMessages();
    piece_sent = std::min(piece_sent, Now() - KeepAlive + .005);   // confirmed soon
}

void Read() {
    char data[2048];
    for (int tries = 0; tries < 256; ++tries) {   // (a flood of strangers' datagrams does not hold the thread)
        sockaddr_in from{};
        socklen_t length = sizeof from;
        const int got = static_cast<int>(recvfrom(sock, data, sizeof data, 0, reinterpret_cast<sockaddr*>(&from), &length));
        if (got <= 0) return;
        CoopHeader h;
        if (got < static_cast<int>(sizeof h)) continue;
        std::memcpy(&h, data, sizeof h);
        if (std::memcmp(h.magic, CoopMagic, 4) != 0 || h.version != CoopVersion || h.size != got) continue;
        const std::lock_guard<std::mutex> guard(lock);
        if (hosting && !have_peer) {
            if (h.kind != CoopStream) continue;
            peer = from;
            have_peer = true;
        } else if (!Same(from, peer)) continue;
        heard = Now();
        if (told_gone && partner) std::fprintf(stderr, "coop: the partner is back\n");
        told_gone = false;
        if (h.kind == CoopStream) Piece(data, got);
        else if (h.kind == CoopState && partner) {
            states.emplace_back(data, data + got);
            while (states.size() > 64) states.pop_front();
        } else if (h.kind == CoopBye) { heard = -1e9; Gone("their game ended"); }
    }
}

void Work() {
    const std::lock_guard<std::mutex> guard(lock);
    const double now = Now();
    if (!told_gone && now - heard > Silent) Gone("nothing heard from them");
    if (!have_peer) return;
    if (partner && !out.empty()) {
        if (out_sent != out_from && now - out_progress > Again) { out_sent = out_from; out_progress = now; }   // lost: again from there
        if (out_sent == out_from) out_progress = now;
        for (int pieces = 0; pieces < 16; ++pieces) {
            const std::size_t at = out_sent - out_from;
            if (at >= out.size() || at >= Window) break;
            const std::size_t size = std::min(PieceSize, out.size() - at);
            SendPiece(out_sent, out.data() + at, size);
            out_sent += static_cast<std::uint32_t>(size);
        }
    }
    if (now - piece_sent >= KeepAlive) SendPiece(out_sent, nullptr, 0);
}

void Run() {
    while (!stopping) {
        pollfd wait{};
        wait.fd = sock;
        wait.events = POLLIN;
        host_poll(&wait, 1, 5);
        Read();
        Work();
    }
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
        host_close(sock);
        sock = NoSock;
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
    have_peer = !host;
    peer = {};
    peer.sin_family = AF_INET;
    peer.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    peer.sin_port = htons(static_cast<unsigned short>(port));
    std::random_device random;
    do session = random(); while (!session);
    partner = 0;
    told_gone = true;
    heard = -1e9;
    stopping = false;
    runner = new std::thread(Run);
    std::fprintf(stderr, "coop: %s port %d on this computer\n", host ? "waiting for a partner on" : "joining", port);
    return true;
}

void coop_net_close() {
    if (sock == NoSock) return;
    stopping = true;
    if (runner) { runner->join(); delete runner; runner = nullptr; }
    for (int i = 0; i < 3; ++i) {
        const CoopHeader bye = Header(CoopBye, sizeof bye);
        Send(&bye, sizeof bye);
    }
    host_close(sock);
    sock = NoSock;
    have_peer = false;
}

bool coop_net_linked() {
    const std::lock_guard<std::mutex> guard(lock);
    return partner && Now() - heard < Silent;
}

unsigned coop_net_partner() {
    const std::lock_guard<std::mutex> guard(lock);
    return partners;
}

void coop_net_send(const void* data, int size) {
    const std::lock_guard<std::mutex> guard(lock);
    if (partner) Send(data, size);
}

int coop_net_receive(void* data, int size) {
    const std::lock_guard<std::mutex> guard(lock);
    if (states.empty()) return 0;
    const std::string next = std::move(states.front());
    states.pop_front();
    const int n = std::min(size, static_cast<int>(next.size()));
    std::memcpy(data, next.data(), n);
    return n;
}

void coop_net_say(const std::string& message) {
    const std::lock_guard<std::mutex> guard(lock);
    if (!partner) return;
    const std::uint32_t size = static_cast<std::uint32_t>(message.size());
    out.append(reinterpret_cast<const char*>(&size), 4);
    out += message;
}

bool coop_net_hear(std::string& message) {
    const std::lock_guard<std::mutex> guard(lock);
    if (messages.empty()) return false;
    message = std::move(messages.front());
    messages.pop_front();
    return true;
}
