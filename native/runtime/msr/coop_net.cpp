// The co-op link (coop_net.h): one UDP socket, two players, on a thread of its own.
//
// The way to the other: with a connection server both tell it they are there (Here); its answer names the other's address,
// as the internet sees it and in its own network, and both send to both, which opens the way through most routers. Until
// something comes that way, and whenever it stops, the datagrams go through the server as well. Without a server the
// joining player sends to the host's address. Every datagram is sealed (coop_crypto.h): what does not open with the key
// made from the join code is dropped unread, so only someone with the code can be the partner.
//
// The messages go as one stream of bytes, each message with its length before it, in pieces. A piece carries how far its
// sender has the other's stream; what is not confirmed in time is sent again from there. Each side draws a session number
// when it opens the link: a new number is a partner whose game was started anew, and both streams begin again (only once
// the old one is gone: nothing sent again by a stranger can break a link).
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <thread>
#include <vector>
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
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using HostSock = int;
static const HostSock NoSock = -1;
#define host_close close
#define host_poll poll
#endif
#include <cstdlib>
#include "coop_crypto.h"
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
CoopLink how;
CoopSecret secret;
std::array<std::uint8_t, CoopNonceSize> nonce{};   // 16 random bytes for this link, then a count
bool hosting = false, force_relay = false;
sockaddr_in peer{};               // where the partner's datagrams come from directly
double direct_heard = -1e9, relay_heard = -1e9;
std::vector<sockaddr_in> tries;   // where it may be
sockaddr_in server{};
bool have_server = false, server_full = false, partner_there = false;
double server_heard = -1e9, server_told = -1e9, opened = 0;
double round_trip = 0;            // ms, smoothed
std::uint32_t seen_ms = 0;
double seen_at = 0;
double heard = -1e9;
std::uint32_t session = 0, partner = 0, number = 0;   // this side's, the other's (0: not known)
unsigned partners = 0;
bool told_gone = true, other_version = false;

std::string out;                  // the stream still to be confirmed; its first byte is at out_from
std::uint32_t out_from = 0, out_sent = 0;   // (offsets wrap around: only differences count)
double out_progress = 0, piece_sent = 0;
std::uint32_t in_next = 0;
std::map<std::uint32_t, std::string> early;   // pieces ahead of in_next
std::string in;                   // the stream so far, less the messages taken from it
std::deque<std::string> messages, services, states;

bool Same(const sockaddr_in& a, const sockaddr_in& b) { return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port; }

void Put(const std::string& data, const sockaddr_in& to) {
    sendto(sock, data.data(), static_cast<int>(data.size()), 0, reinterpret_cast<const sockaddr*>(&to), sizeof to);
}
bool Direct() { return Now() - direct_heard < 1.5; }

std::string ToServer(char kind) {
    std::string data = "MSCR\x01";
    data += kind;
    data.append(reinterpret_cast<const char*>(secret.room.data()), secret.room.size());
    return data;
}

void Send(const void* data, int size) {
    if (sock == NoSock) return;
    for (int i = 0; i < 8; ++i) if (++nonce[16 + i]) break;
    const std::string sealed = coop_seal(secret.key, nonce, data, static_cast<std::size_t>(size));
    if (Direct()) { Put(sealed, peer); return; }
    for (const sockaddr_in& to : tries) Put(sealed, to);
    if (have_server && partner_there) Put(ToServer(4) + sealed, server);
}

// "name" or "name:port"
bool Resolve(const std::string& text, int port, sockaddr_in& out) {
    std::string name = text;
    if (const std::size_t colon = name.rfind(':'); colon != std::string::npos) {
        port = std::atoi(name.c_str() + colon + 1);
        name.resize(colon);
    }
    if (name.empty() || port <= 0 || port > 65535) return false;
    addrinfo want{}, *found = nullptr;
    want.ai_family = AF_INET;
    want.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(name.c_str(), nullptr, &want, &found) != 0 || !found) return false;
    std::memcpy(&out, found->ai_addr, sizeof out);
    freeaddrinfo(found);
    out.sin_port = htons(static_cast<unsigned short>(port));
    return true;
}
void Try(const sockaddr_in& where) {
    if (!where.sin_port || !where.sin_addr.s_addr || force_relay) return;
    for (const sockaddr_in& t : tries) if (Same(t, where)) return;
    if (tries.size() >= 8) tries.erase(tries.begin());
    tries.push_back(where);
}

// This computer's address in its own network, the one that leads to the server
sockaddr_in Own() {
    sockaddr_in own{};
    socklen_t length = sizeof own;
    const HostSock s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == NoSock) return own;
    if (connect(s, reinterpret_cast<const sockaddr*>(&server), sizeof server) == 0) getsockname(s, reinterpret_cast<sockaddr*>(&own), &length);
    host_close(s);
    sockaddr_in bound{};
    length = sizeof bound;
    if (getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &length) == 0) own.sin_port = bound.sin_port;
    return own;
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
    piece.seen_ms = seen_ms;
    piece.held_ms = seen_at > 0 ? static_cast<std::uint32_t>((Now() - seen_at) * 1000) : 0;
    std::memcpy(data.data(), &piece, sizeof piece);
    if (size) std::memcpy(data.data() + sizeof piece, bytes, size);
    Send(data.data(), static_cast<int>(data.size()));
    piece_sent = Now();
}

void Restart() {   // a partner that is new, or whose game is
    out.clear(); out_from = out_sent = 0;
    in.clear(); in_next = 0; early.clear();
    messages.clear(); services.clear(); states.clear();
    ++partners;
}

void Gone(const char* how) {
    if (!told_gone) std::fprintf(stderr, "coop: the partner is gone (%s)\n", how);
    told_gone = true;
    direct_heard = relay_heard = -1e9;
}

// The messages that are whole
void TakeMessages() {
    for (;;) {
        std::uint32_t size = 0;
        if (in.size() < 4) return;
        std::memcpy(&size, in.data(), 4);
        if (size > LongestMessage) { in.clear(); partner = 0; return; }   // not one of ours: the link begins again
        if (in.size() < 4 + static_cast<std::size_t>(size)) return;
        std::string message = in.substr(4, size);
        (!message.empty() && static_cast<unsigned char>(message[0]) >= CoopService ? services : messages).push_back(std::move(message));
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
    if (piece.seen_ms) {
        const double trip = static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<unsigned long long>(Now() * 1000)) - piece.seen_ms - piece.held_ms);
        if (trip >= 0 && trip < 10000) round_trip = round_trip > 0 ? round_trip + (trip - round_trip) * .1 : trip;
    }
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

void FromServer(const char* data, int size) {
    server_heard = Now();
    if (data[5] != 2 || size < 25) return;
    server_full = data[12] == 2;
    partner_there = data[12] == 1;
    if (!partner_there) return;
    sockaddr_in where{};
    where.sin_family = AF_INET;
    for (const int at : {13, 19}) {
        std::memcpy(&where.sin_addr.s_addr, data + at, 4);
        std::memcpy(&where.sin_port, data + at + 4, 2);
        Try(where);
    }
}

// A datagram of the partner's, opened
void FromPartner(const std::string& data) {
    CoopHeader h;
    if (data.size() < sizeof h) return;
    std::memcpy(&h, data.data(), sizeof h);
    if (std::memcmp(h.magic, CoopMagic, 4) != 0 || h.size != data.size()) return;
    if (h.version != CoopVersion) { other_version = true; return; }
    other_version = false;
    if (h.kind == CoopStream) {
        CoopPiece piece;
        if (data.size() < sizeof piece) return;
        std::memcpy(&piece, data.data(), sizeof piece);
        if (piece.session == session || !piece.session) return;   // (this side's own, come back)
        if (piece.session != partner) {
            if (partner && !told_gone) return;   // still linked with the one before
        } else if (told_gone) std::fprintf(stderr, "coop: the partner is back\n");
        heard = Now();
        seen_ms = h.time_ms;
        seen_at = heard;
        Piece(data.data(), static_cast<int>(data.size()));
        told_gone = false;
        return;
    }
    if (!partner || told_gone) return;   // (what shows the partner, or a goodbye, of a link that has ended)
    heard = Now();
    if (h.kind == CoopState) {
        if (static_cast<std::int32_t>(h.time_ms - seen_ms) > 0) { seen_ms = h.time_ms; seen_at = heard; }
        states.push_back(data);
        while (states.size() > 64) states.pop_front();
    } else if (h.kind == CoopBye) {
        heard = -1e9;
        Gone("their game ended");
    }
}

void Read() {
    char data[2048];
    std::string opened_data;
    for (int count = 0; count < 256; ++count) {   // (a flood of strangers' datagrams does not hold the thread)
        sockaddr_in from{};
        socklen_t length = sizeof from;
        const int got = static_cast<int>(recvfrom(sock, data, sizeof data, 0, reinterpret_cast<sockaddr*>(&from), &length));
        if (got <= 0) return;
        const std::lock_guard<std::mutex> guard(lock);
        if (have_server && Same(from, server) && got >= 6 && std::memcmp(data, "MSCR\x01", 5) == 0) {
            if (data[5] == 5 && coop_unseal(secret.key, data + 6, static_cast<std::size_t>(got - 6), opened_data)) {
                relay_heard = Now();
                partner_there = true;   // (known before the server says so)
                FromPartner(opened_data);
            } else if (data[5] == 2) FromServer(data, got);
            continue;
        }
        if (force_relay || !coop_unseal(secret.key, data, static_cast<std::size_t>(got), opened_data)) continue;
        if (!Direct() || Same(from, peer)) { peer = from; direct_heard = Now(); }
        Try(from);
        FromPartner(opened_data);
    }
}

void Work() {
    const std::lock_guard<std::mutex> guard(lock);
    const double now = Now();
    if (!told_gone && now - heard > Silent) Gone("nothing heard from them");
    if (have_server && now - server_told >= (partner && !told_gone ? 5. : 1.)) {
        server_told = now;
        std::string here = ToServer(1);
        here += static_cast<char>(hosting ? 0 : 1);
        const sockaddr_in own = Own();
        here.append(reinterpret_cast<const char*>(&own.sin_addr.s_addr), 4);
        here.append(reinterpret_cast<const char*>(&own.sin_port), 2);
        here.resize(64, '\0');
        Put(here, server);
    }
    if (partner && !told_gone && !out.empty()) {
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
    bool resolved = false;
    double again = 0;
    while (!stopping) {
        if (!resolved && Now() >= again) {   // (the names are looked up here: it can take seconds)
            again = Now() + 5;
            sockaddr_in where{};
            if (!how.server.empty() && Resolve(how.server, CoopServerPort, where)) {
                const std::lock_guard<std::mutex> guard(lock);
                server = where;
                have_server = true;
            }
            const bool addressed = how.address.empty() || Resolve(how.address, CoopPort, where);
            if (!how.address.empty() && addressed) {
                const std::lock_guard<std::mutex> guard(lock);
                Try(where);
            }
            resolved = addressed && (how.server.empty() || have_server);
        }
        pollfd wait{};
        wait.fd = sock;
        wait.events = POLLIN;
        host_poll(&wait, 1, 5);
        Read();
        Work();
    }
}

}   // namespace

bool coop_net_open(const CoopLink& link) {
    coop_net_close();
    const std::string code = coop_code_clean(link.code);
    if (code.empty()) { std::fprintf(stderr, "coop: that is no join code\n"); return false; }
#ifdef _WIN32
    static const bool started = [] { WSADATA data; return WSAStartup(MAKEWORD(2, 2), &data) == 0; }();
    if (!started) return false;
#endif
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock == NoSock) return false;
    sockaddr_in here{};
    here.sin_family = AF_INET;
    // (PWR_COOP_LOCAL=1, tests: on this computer only, so no firewall asks)
    const bool local = link.local || std::getenv("PWR_COOP_LOCAL") != nullptr;
    here.sin_addr.s_addr = htonl(local ? INADDR_LOOPBACK : INADDR_ANY);
    here.sin_port = htons(static_cast<unsigned short>(link.host ? link.port : 0));
    int bound = bind(sock, reinterpret_cast<sockaddr*>(&here), sizeof here);
    if (bound != 0 && link.host && !link.server.empty()) {   // (with a server any port does)
        here.sin_port = 0;
        bound = bind(sock, reinterpret_cast<sockaddr*>(&here), sizeof here);
    }
    if (bound != 0) {
        std::fprintf(stderr, "coop: port %d is taken\n", link.port);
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
    how = link;
    hosting = link.host;
    force_relay = std::getenv("PWR_COOP_RELAY") != nullptr;   // (tests: only through the server)
    secret = coop_code_secret(code);
    std::random_device random;
    for (int i = 0; i < 16; ++i) nonce[i] = static_cast<std::uint8_t>(random());
    for (int i = 16; i < 24; ++i) nonce[i] = 0;
    do session = random(); while (!session);
    tries.clear();
    partner = 0;
    have_server = server_full = partner_there = other_version = false;
    told_gone = true;
    heard = direct_heard = relay_heard = server_heard = server_told = -1e9;
    round_trip = 0;
    seen_at = 0;
    opened = Now();
    stopping = false;
    runner = new std::thread(Run);
    // (the code is the key: it is not logged)
    std::fprintf(stderr, "coop: %s%s%s\n", link.host ? "hosting, waiting for a partner" : "joining", link.server.empty() ? "" : " through the connection server",
                 local ? " on this computer" : "");
    return true;
}

void coop_net_close() {
    if (sock == NoSock) return;
    // what is still on its way first: an item taken just before the game ends is the partner's too
    for (const double until = Now() + 2; Now() < until; std::this_thread::sleep_for(std::chrono::milliseconds(5))) {
        const std::lock_guard<std::mutex> guard(lock);
        if (!partner || told_gone || out.empty()) break;
    }
    stopping = true;
    if (runner) { runner->join(); delete runner; runner = nullptr; }
    for (int i = 0; partner && i < 3; ++i) {
        const CoopHeader bye = Header(CoopBye, sizeof bye);
        Send(&bye, sizeof bye);
    }
    host_close(sock);
    sock = NoSock;
    partner = 0;
    heard = -1e9;
}

std::string coop_net_status() {
    const std::lock_guard<std::mutex> guard(lock);
    if (sock == NoSock) return "Off";
    const double now = Now();
    if (partner && now - heard < Silent) {
        char text[96];
        std::snprintf(text, sizeof text, "Linked with your partner %s, %.0f ms", Direct() ? "directly" : "through the connection server", round_trip);
        return text;
    }
    if (other_version) return "Your partner has another version of msr2ds: both need the same";
    if (server_full) return "Two players are already using this join code";
    if (!how.server.empty() && now - server_heard > 8 && now - opened > 8) return "No answer from the connection server " + how.server;
    if (!hosting && how.server.empty() && tries.empty() && now - opened > 8) return "The address " + how.address + " was not found";
    return hosting ? "Waiting for your partner" : "Looking for your partner's game";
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

bool coop_net_hear(std::string& message, bool service) {
    const std::lock_guard<std::mutex> guard(lock);
    std::deque<std::string>& from = service ? services : messages;
    if (from.empty()) return false;
    message = std::move(from.front());
    from.pop_front();
    return true;
}
