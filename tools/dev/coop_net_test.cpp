// Tries the co-op link (native/runtime/msr/coop_net.cpp) without the game: two of these talk to each other, directly or
// through tools/coop-server. tools/dev/coop_net_test.py builds and runs them in every way a pair can meet.
//   coop_net_test host|join <code> <port> [server=<address>] [address=<address>] [messages=<n>] [restart=1] [expect=none]
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include "coop_net.h"
static double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static std::string Message(int n, char side) {   // of every size up to some 20 kB, every seventh a service one
    std::string m(1, n % 7 == 3 ? static_cast<char>(CoopService + 1) : '\1');
    m += side; m += std::to_string(n) + ":";
    for (int i = 0, size = n * 7919 % 20000; i < size; ++i) m += static_cast<char>(i * 31 + n);
    return m;
}
int main(int argc, char** argv) {
    CoopLink link; int total = 60; bool restart = false, none = false;
    link.host = !std::strcmp(argv[1], "host"); link.code = argv[2]; link.port = link.host ? std::atoi(argv[3]) : 0; link.local = true;
    for (int i = 4; i < argc; ++i) {
        const std::string a = argv[i], v = a.substr(a.find('=') + 1);
        if (a.rfind("server=", 0) == 0) link.server = v; else if (a.rfind("address=", 0) == 0) link.address = v;
        else if (a.rfind("messages=", 0) == 0) total = std::stoi(v); else if (a == "restart=1") restart = true; else if (a == "expect=none") none = true;
    }
    const double start = Now(); double linked_at = 0, done_at = 0; unsigned known = 0; int next[2] = {}, wrong = 0, states = 0, meetings = 0, sent = 0; bool restarted = false, there = false;   // there: met since the link was opened
    const char mine = link.host ? 'h' : 'j', theirs = link.host ? 'j' : 'h';
    if (!coop_net_open(link)) { std::puts("not open"); return 1; }
    const auto expected = [&](bool service) { int& n = next[service]; while (n < total && (n % 7 == 3) != service) ++n; return n; };
    while (Now() - start < (none ? 7 : 60)) {
        if (const unsigned p = coop_net_partner(); p != known) { known = p; there = true; ++meetings; next[0] = next[1] = sent = 0; done_at = 0; if (!linked_at) linked_at = Now(); }
        if (there && sent < total) coop_net_say(Message(sent++, mine));
        char state[700]; std::memset(state, 0, sizeof state); CoopHeader h{}; std::memcpy(h.magic, CoopMagic, 4); h.version = CoopVersion; h.kind = CoopState; h.size = sizeof state; std::memcpy(state, &h, sizeof h);
        if (there) coop_net_send(state, sizeof state);
        while (coop_net_receive(state, sizeof state)) ++states;
        std::string m;
        for (const bool service : {false, true}) while (coop_net_hear(m, service)) { const int n = expected(service); if (m != Message(n, theirs) && !wrong++) std::fprintf(stderr, "message %d: %zu bytes '%.12s', not %zu '%.12s'\n", n, m.size(), m.c_str(), Message(n, theirs).size(), Message(n, theirs).c_str()); ++next[service]; }
        if (there && sent == total && expected(false) == total && expected(true) == total) {
            if (!done_at) done_at = Now();
            if (restart && !restarted && !link.host) { restarted = true; coop_net_close(); known = coop_net_partner(); there = false; done_at = 0; coop_net_open(link); continue; }
            if (Now() - done_at > (restart && link.host && meetings < 2 ? 20 : 1.5)) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    const std::string status = coop_net_status(); const bool complete = known && expected(false) == total && expected(true) == total;
    const bool good = none ? !known : complete && !wrong && (!restart || meetings == 2);
    std::printf("%s %s: linked after %.2f s, %d messages in %.2f s, %d wrong, %d states, met %d times; %s\n", good ? "ok  " : "FAIL", argv[1], linked_at ? linked_at - start : -1,
                complete ? total : expected(false), done_at ? done_at - linked_at : -1, wrong, states, meetings, status.c_str());
    coop_net_close();
    return !good;
}
