// The co-op link (coop_net.h): the gminustwo ports' room service and a WebRTC connection (netrelay.cpp), on a thread of
// its own.
//
// Finding each other: the host opens a room on the room service (a Cloudflare Worker, wss://relay.gminustwo.workers.dev,
// shared with 3D New Land and 3DWorldRecomp; its code is in 3DWorldRecomp's service/relay), which gives it a
// six-character code. The host's game keeps its room while it hosts, so a partner can join, leave and join again: their
// launcher first, for the save, then their game, and again after a restart or a lost connection. The one who joins looks
// the code up, takes the seat and makes the offer; the two pass WebRTC's few messages through the service, then the
// joining side lets its socket go (the host's stays: it is the room). Play never passes through the service: the
// connection is encrypted end to end (DTLS) and goes through Cloudflare's TURN relay, so neither player learns the
// other's address; or directly where one works, with CoopLink::direct (MSR_COOP_DIRECT=1).
//
// Two channels: "ctrl", reliable and in order, carries the messages (coop_net_say; a long one in parts) and a word each
// second that shows the partner is still there; "play", unordered and never sent again, what shows each player
// (coop_net_send). A new connection is a new partner: what was on its way to the one before is dropped.
//
// Open games: a host may list its game (CoopLink::listed, with a name) in the service's list of msr2ds's games, which
// the launcher shows (coop_net_rooms). While a partner is there the room says it is full (no one else can take the
// seat), and open again once they are gone. The one who joins from the launcher leaves after the save with a token
// ('R'); its game, started on that save, gives it back on connecting ('H'), and for ten minutes the host takes no other
// partner (one who cannot show it is told so, 'X', and stops trying): a stranger from the list cannot take the place
// of the partner whose game is starting.
// The log names no address and shows two characters of a room code.
//
// Local co-op (CoopLink::local, ../local_coop.h): none of that. The partner's game is on this computer, and the same two
// channels are in memory both share, read and written as the game asks (Pump); it is there as long as its program runs.
// Tests: PWR_COOP_LAG=<ms>[:<loss %>] what this side sends goes that much later, and that share of the "play" datagrams
// is lost; PWR_COOP_SERVICE=<wss url> another room service; PWR_COOP_CODE_FILE=<path> the host writes its code there.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <random>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/select.h>
#endif
#include "../local_coop.h"
#include "../netrelay.h"
#include "coop_net.h"

namespace {

constexpr const char* ServiceDefault = "wss://relay.gminustwo.workers.dev";
constexpr const char* GameId = "00040000001bb200";   // the room service's name for msr2ds (the USA release's program; every release)
constexpr int Proto = 1;
constexpr const char* CodeChars = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";   // the service's (no I, L, O, 0, 1)
constexpr std::size_t CodeLength = 6;
constexpr double Silent = 6;          // seconds without a word: the partner is gone
constexpr double KeepAlive = 1;
constexpr double Attempt = 30;        // to connect, once the seat is taken
constexpr std::size_t PartSize = 16000, LongestMessage = 8u << 20;
enum : char { Whole = 'M', Part = 'P', Last = 'E', Alive = 'K', Bye = 'B', Hello = 'H', Reserve = 'R', Refused = 'X' };   // on "ctrl"

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

enum class Phase { Off, Opening, Waiting, Looking, Connecting, Linked, Failed };

std::mutex lock;   // all below
std::thread* runner = nullptr;   // (a pointer: a program that ends without closing the link is no error)
std::atomic<bool> stopping{false};
// the list of open games (the launcher, while it shows them)
int lobby = 0;
bool lobby_open = false;
double lobby_made = -100, lobby_asked = 0, rooms_wanted = -100;
std::vector<CoopRoom> rooms;
// hosting: the place kept for a partner whose game is starting, and the hello due from a new one
std::string reserved_token;
double reserved_until = 0, hello_due = 0;
CoopLink how;
Phase phase = Phase::Off;
std::string trouble;               // the latest, for the status
// the room service
std::string service;
int ws = 0;
bool ws_open = false;
double ws_at = 0;
std::string code, token;           // the room's
bool created = false;
double lost_at = 0, retry_at = 0;  // the host's socket dropped: trying again
std::vector<NrIce> ice;
bool relay_ok = false;
double join_at = 0;                // joining: the next try
bool ever_linked = false;
// the connection
int pc = 0, seat = 0;
bool channel_open[2] = {};
bool up = false;
double pc_at = 0, heard = -1e9, kept = 0;
unsigned partners = 0;
// what comes
std::string assembling;            // a long message's parts so far
std::deque<std::string> messages, services, states;
// for the log: every 30 s while linked
double stats_at = 0;
unsigned states_in = 0, states_out = 0, states_missed = 0;
std::uint32_t last_number = 0;
// tests
int lag_ms = 0, loss_percent = 0;
std::mt19937 dice{0x5eed};
struct Late { double at; int channel; std::string data; };
std::deque<Late> late;
// local co-op
std::deque<std::string> backlog;   // "ctrl" messages there was no room for yet
unsigned local_number = 0;         // which start of player 2's game this is linked with

std::string Code2() { return code.size() >= 2 ? code.substr(0, 2) + "...." : "--"; }

// ---- the service's messages: flat JSON, its own ----
bool JsonText(const std::string& j, const char* key, std::string& out) {
    const std::string pattern = std::string("\"") + key + "\":\"";
    std::size_t at = j.find(pattern);
    if (at == std::string::npos) return false;
    out.clear();
    for (at += pattern.size(); at < j.size() && j[at] != '"'; ++at) {
        char c = j[at];
        if (c == '\\' && at + 1 < j.size()) {
            c = j[++at];
            if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t';
            else if (c == 'u' && at + 4 < j.size()) { c = static_cast<char>(std::strtol(j.substr(at + 1, 4).c_str(), nullptr, 16)); at += 4; }
        }
        out += c;
    }
    return true;
}
long JsonNumber(const std::string& j, const char* key, long otherwise) {
    const std::string pattern = std::string("\"") + key + "\":";
    const std::size_t at = j.find(pattern);
    return at == std::string::npos ? otherwise : std::strtol(j.c_str() + at + pattern.size(), nullptr, 10);
}
bool JsonTrue(const std::string& j, const char* key) { return j.find(std::string("\"") + key + "\":true") != std::string::npos; }
std::string JsonEscape(const std::string& s) {
    std::string out;
    for (const char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == '"' || c == '\\') { out += '\\'; out += ch; }
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c < 0x20) { char u[8]; std::snprintf(u, sizeof u, "\\u%04x", c); out += u; }
        else out += ch;
    }
    return out;
}
// ice: [{urls: [...], username, credential}, ...]
void TakeIce(const std::string& j) {
    ice.clear();
    std::size_t at = j.find("\"ice\":[");
    if (at == std::string::npos) return;
    at += 7;
    while (at < j.size() && j[at] != ']' && ice.size() < 8) {
        const std::size_t open = j.find('{', at), close = open == std::string::npos ? open : j.find('}', open);
        if (close == std::string::npos) break;
        const std::string object = j.substr(open, close - open + 1);
        std::string user, pass;
        JsonText(object, "username", user);
        JsonText(object, "credential", pass);
        const std::size_t urls = object.find("\"urls\":[");
        for (std::size_t u = urls == std::string::npos ? std::string::npos : urls + 8; u != std::string::npos && ice.size() < 8;) {
            const std::size_t a = object.find('"', u), end = object.find(']', u);
            if (a == std::string::npos || a > end) break;
            const std::size_t b = object.find('"', a + 1);
            if (b == std::string::npos) break;
            const std::string url = object.substr(a + 1, b - a - 1);
            if ((url.rfind("stun:", 0) == 0 || url.rfind("turn:", 0) == 0) && url.size() < sizeof(NrIce::url) && user.size() < sizeof(NrIce::user) &&
                pass.size() < sizeof(NrIce::pass)) {
                NrIce one{};
                std::snprintf(one.url, sizeof one.url, "%s", url.c_str());
                std::snprintf(one.user, sizeof one.user, "%s", user.c_str());
                std::snprintf(one.pass, sizeof one.pass, "%s", pass.c_str());
                ice.push_back(one);
            }
            u = b + 1;
        }
        at = close + 1;
    }
}
// What one who joins checks before taking the seat: the same co-op on both sides (base64, as the service wants it)
std::string RoomInfo() {
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const std::string raw = "msr2ds co-op " + std::to_string(CoopVersion);
    std::string out;
    for (std::size_t i = 0; i < raw.size(); i += 3) {
        const auto byte = [&](std::size_t k) { return k < raw.size() ? static_cast<std::uint32_t>(static_cast<unsigned char>(raw[k])) : 0u; };
        const std::uint32_t v = byte(i) << 16 | byte(i + 1) << 8 | byte(i + 2);
        out += B64[v >> 18];
        out += B64[(v >> 12) & 63];
        out += i + 1 < raw.size() ? B64[(v >> 6) & 63] : '=';
        out += i + 2 < raw.size() ? B64[v & 63] : '=';
    }
    return out;
}
std::string ServiceWhy(const std::string& why) {
    if (why == "no-room") return "There is no open game with that code: check it with your partner.";
    if (why == "full") return "Two players are already in that game.";
    if (why == "closed") return "Your partner's game is no longer open.";
    if (why == "update") return "This version of msr2ds is too old for the room service: update it.";
    if (why == "busy" || why == "limit" || why == "capacity") return "The room service is busy: try again in a minute.";
    return "The room service cannot open a game now: try again later.";
}

// ---- sending (under lock) ----
void Put(int channel, const std::string& data) {
    if (how.local) {
        if (!up) return;
        if (channel == 1) { local_link_put(1, data.data(), static_cast<int>(data.size())); return; }   // (full: lost, as on the way)
        backlog.push_back(data);
        while (!backlog.empty() && local_link_put(0, backlog.front().data(), static_cast<int>(backlog.front().size()))) backlog.pop_front();
        return;
    }
    if (!up || !pc) return;
    if (lag_ms > 0) { late.push_back({Now() + lag_ms / 1000.0, channel, data}); return; }
    nr_pc_send(pc, channel, data.data(), static_cast<int>(data.size()));
}

// ---- the end of a link, or of an attempt (under lock) ----
void ClosePc() {
    if (pc) nr_pc_close(pc);
    pc = 0;
    up = false;
    channel_open[0] = channel_open[1] = false;
    late.clear();
}
void CloseService() {
    if (ws) {
        if (how.host && created && ws_open) nr_ws_send(ws, "{\"t\":\"close\"}");
        nr_ws_close(ws);
    }
    ws = 0;
    ws_open = false;
}
void Fail(const std::string& why) {
    std::fprintf(stderr, "coop: %s\n", why.c_str());
    trouble = why;
    ClosePc();
    CloseService();
    created = false;
    phase = Phase::Failed;
}
void TryAgain(const std::string& why, double after) {   // joining: the next look at the room
    if (!why.empty() && why != trouble) std::fprintf(stderr, "coop: %s (trying again)\n", why.c_str());
    trouble = why;
    ClosePc();
    CloseService();
    phase = Phase::Looking;
    join_at = Now() + after;
}
void RoomState(bool full);
void Gone(const char* why) {
    std::fprintf(stderr, "coop: the partner is gone (%s)\n", why);
    ClosePc();
    seat = 0;
    hello_due = 0;
    if (how.host) { phase = created ? Phase::Waiting : Phase::Opening; trouble.clear(); RoomState(false); }
    else TryAgain("", 2);   // (their game may be back: a lost connection, a restart)
}
void Refuse(const char* why) {   // hosting: a partner who is not the one the place is kept for
    if (pc) nr_pc_send(pc, 0, "X", 1);
    Gone(why);
}

// ---- the room service (under lock) ----
void RoomState(bool full) {   // the host's room: taking a partner or not (the list shows it)
    if (!how.host || !created || !ws || !ws_open) return;
    const std::string message = std::string("{\"t\":\"info\",\"players\":") + (full ? "2" : "1") + ",\"open\":" + (full ? "false" : "true") + "}";
    nr_ws_send(ws, message.c_str());
}
void OpenService(const std::string& path) {
    CloseService();
    ws_at = Now();
    ws = nr_ws_open((service + path).c_str());
}
void SignalOut(bool description, const std::string& text) {   // this side's offer or answer, or a candidate, to the other
    const std::size_t nl = text.find('\n');
    if (nl == std::string::npos || !ws) return;
    const std::string head = JsonEscape(text.substr(0, nl)), body = JsonEscape(text.substr(nl + 1));
    const std::string to = how.host ? "\"to\":" + std::to_string(seat) + "," : "";
    const std::string message = description ? "{\"t\":\"signal\"," + to + "\"data\":{\"type\":\"" + head + "\",\"sdp\":\"" + body + "\"}}"
                                            : "{\"t\":\"signal\"," + to + "\"data\":{\"mid\":\"" + head + "\",\"cand\":\"" + body + "\"}}";
    nr_ws_send(ws, message.c_str());
}
bool Connect(bool offerer) {
    if (!how.direct && !relay_ok) {
        const std::string why = "The private relay is not available right now: try again later.";
        if (how.host) Fail(why);
        else TryAgain(why, 30);
        return false;
    }
    ClosePc();
    messages.clear(); services.clear(); states.clear(); assembling.clear();   // (a new partner's begin here)
    pc_at = Now();
    pc = nr_pc_new(ice.data(), static_cast<int>(ice.size()), !how.direct, offerer);
    if (!pc) { Fail("The connection could not be set up (see the log)."); return false; }
    phase = Phase::Connecting;
    return true;
}
void FromService(const std::string& j) {
    std::string t;
    if (!JsonText(j, "t", t)) return;
    if (t == "hello" && how.host) {
        const std::string create = "{\"t\":\"create\",\"scene\":0,\"max\":2,\"name\":\"" + JsonEscape(how.name.empty() ? "Player" : how.name) +
                                   "\",\"public\":" + (how.listed ? "true" : "false") + ",\"info\":\"" + RoomInfo() + "\"}";
        nr_ws_send(ws, create.c_str());
    } else if (t == "created" && how.host) {
        JsonText(j, "code", code);
        JsonText(j, "token", token);
        TakeIce(j);
        relay_ok = JsonTrue(j, "relay");
        created = true;
        if (phase == Phase::Opening) phase = Phase::Waiting;
        std::fprintf(stderr, "coop: game %s open on the room service (%.0f ms)%s; relay %s\n", Code2().c_str(), 1000 * (Now() - ws_at),
                     how.listed ? ", in the list of open games" : "", relay_ok ? "ready" : "not available");
        if (!relay_ok && !how.direct) { Fail("The private relay is not available right now: try again later."); return; }
        if (const char* path = std::getenv("PWR_COOP_CODE_FILE")) {   // (tests: the one joining reads it)
            if (std::FILE* f = std::fopen(path, "wb")) { std::fprintf(f, "%s\n", code.c_str()); std::fclose(f); }
        }
    } else if (t == "resumed") {
        std::fprintf(stderr, "coop: back on the room service\n");
        lost_at = 0;
        RoomState(up);
    } else if (t == "member" && how.host) {
        const int id = static_cast<int>(JsonNumber(j, "id", 0));
        if (up && Now() - heard > Silent) Gone("nothing heard from them, and someone joins");
        if (!up) { ClosePc(); seat = id; if (phase == Phase::Connecting) phase = Phase::Waiting; }
    } else if (t == "left" && how.host) {
        if (!up && pc && JsonNumber(j, "id", 0) == seat) { ClosePc(); seat = 0; phase = Phase::Waiting; }   // they gave up
    } else if (t == "signal") {
        std::string value, type, mid;
        if (JsonText(j, "cand", value)) {
            JsonText(j, "mid", mid);
            if (pc) nr_pc_candidate(pc, mid.c_str(), value.c_str());
        } else if (JsonText(j, "type", type) && JsonText(j, "sdp", value)) {
            if (how.host && type == "offer" && !up && seat && JsonNumber(j, "from", 0) == seat) {
                if (Connect(false)) nr_pc_remote(pc, "offer", value.c_str());
            } else if (!how.host && type == "answer" && pc) nr_pc_remote(pc, "answer", value.c_str());
        }
    } else if (t == "room" && !how.host && phase == Phase::Looking) {
        std::string info;
        if (!JsonText(j, "info", info) || info != RoomInfo()) { Fail("Your partner has another version of msr2ds: both need the same."); return; }
        if (j.find("\"open\":false") != std::string::npos) { TryAgain(ServiceWhy("full"), 5); return; }
        nr_ws_send(ws, "{\"t\":\"join\"}");
    } else if (t == "joined" && !how.host) {
        TakeIce(j);
        relay_ok = JsonTrue(j, "relay");
        Connect(true);
    } else if (t == "error" || t == "closed") {
        std::string why;
        JsonText(j, "why", why);
        if (how.host) {
            created = false;
            if (!up) Fail(ServiceWhy(why));
            else CloseService();   // (the game goes on; no one new can join)
        } else if (!up) {
            if (!ever_linked && (why == "no-room" || why == "update")) Fail(ServiceWhy(why));
            else if (t == "error" && why == "closed") TryAgain("That game is not taking a partner right now.", 5);   // (one is in it)
            else TryAgain(ServiceWhy(why), 5);
        }
    }
}
void ServiceLost() {
    ws = 0;
    ws_open = false;
    if (phase == Phase::Off || phase == Phase::Failed) return;
    if (how.host) {
        if (!created) { Fail("The room service cannot be reached. Is the internet connection up?"); return; }
        if (!lost_at) { lost_at = Now(); std::fprintf(stderr, "coop: the room service's connection dropped: reconnecting\n"); }
        retry_at = Now() + 3;   // (the room waits a minute for its host)
        return;
    }
    if (!up) TryAgain("The room service cannot be reached. Is the internet connection up?", 5);
}

// ---- what the library says (under lock) ----
void FromPartnerCtrl(const std::uint8_t* data, int size) {
    const char kind = static_cast<char>(data[0]);
    const std::string bytes(reinterpret_cast<const char*>(data) + 1, static_cast<std::size_t>(size - 1));
    std::string message;
    if (kind == Whole) message = bytes;
    else if (kind == Part || kind == Last) {
        if (assembling.size() + bytes.size() > LongestMessage) { assembling.clear(); return; }
        assembling += bytes;
        if (kind == Part) return;
        message.swap(assembling);
        assembling.clear();
    } else {
        if (kind == Bye) Gone("their game ended");
        else if (kind == Reserve && how.host) {   // the partner's launcher goes, and their game is to come
            reserved_token = bytes;
            reserved_until = Now() + 600;
            std::fprintf(stderr, "coop: the place is kept for the partner's game\n");
        } else if (kind == Hello && how.host) {
            hello_due = 0;
            if (Now() < reserved_until) {
                if (bytes == reserved_token) { reserved_until = 0; std::fprintf(stderr, "coop: the partner's game took its place\n"); }
                else Refuse("not the partner the place is kept for");
            }
        } else if (kind == Refused && !how.host) Fail("That game keeps its place for another player: try again later.");
        return;
    }
    if (message.empty()) return;
    (static_cast<unsigned char>(message[0]) >= CoopService ? services : messages).push_back(std::move(message));
}
void FromPartnerPlay(const std::uint8_t* data, int size) {
    CoopHeader h;
    if (size < static_cast<int>(sizeof h)) return;
    std::memcpy(&h, data, sizeof h);
    if (std::memcmp(h.magic, CoopMagic, 4) != 0 || h.version != CoopVersion || h.size != size) return;
    ++states_in;
    if (last_number && h.number > last_number + 1 && h.number - last_number < 1000) states_missed += h.number - last_number - 1;
    if (h.number > last_number) last_number = h.number;
    states.emplace_back(reinterpret_cast<const char*>(data), static_cast<std::size_t>(size));
    while (states.size() > 64) states.pop_front();
}
// Local co-op: the partner's game looked for, what came taken in, what waits sent (under lock)
void Pump() {
    if (!how.local || phase == Phase::Off) return;
    const bool there = local_link_up() != 0;
    if (there && (!up || local_number != local_link_number())) {
        up = true;
        local_number = local_link_number();
        phase = Phase::Linked;
        ++partners;
        messages.clear(); services.clear(); states.clear(); assembling.clear(); backlog.clear();
        std::fprintf(stderr, "coop: linked with the other player's game on this computer\n");
    } else if (!there && up) {
        up = false;
        phase = Phase::Waiting;
        std::fprintf(stderr, "coop: the other player's game is gone\n");
    }
    if (!up) return;
    heard = Now();
    while (!backlog.empty() && local_link_put(0, backlog.front().data(), static_cast<int>(backlog.front().size()))) backlog.pop_front();
    static std::uint8_t data[PartSize + 64];
    for (int n; (n = local_link_get(0, data, sizeof data)) > 0;) FromPartnerCtrl(data, n);
    for (int n; (n = local_link_get(1, data, sizeof data)) > 0;) FromPartnerPlay(data, n);
}
// The list of open games: {t: "rooms", rooms: [{code, name, players, max, info}, ...]}
void TakeRooms(const std::string& j) {
    std::vector<CoopRoom> found;
    std::size_t at = j.find("\"rooms\":[");
    if (at == std::string::npos) return;
    bool quoted = false;
    std::size_t open = std::string::npos;
    for (at += 9; at < j.size() && found.size() < 50; ++at) {
        const char c = j[at];
        if (quoted) { if (c == '\\') ++at; else if (c == '"') quoted = false; continue; }
        if (c == '"') quoted = true;
        else if (c == '{') open = at;
        else if (c == '}' && open != std::string::npos) {
            const std::string object = j.substr(open, at - open + 1);
            CoopRoom room;
            std::string info;
            JsonText(object, "code", room.code);
            JsonText(object, "name", room.name);
            JsonText(object, "info", info);
            room.players = static_cast<int>(JsonNumber(object, "players", 1));
            room.max = static_cast<int>(JsonNumber(object, "max", 2));
            room.same = info == RoomInfo();
            if (!room.code.empty()) found.push_back(room);
            open = std::string::npos;
        } else if (c == ']') break;
    }
    rooms = std::move(found);
}
void Event(const NrEvent& e) {
    if (lobby && e.id == lobby && (e.kind == NR_WS_OPEN || e.kind == NR_WS_TEXT || e.kind == NR_WS_CLOSED)) {
        if (e.kind == NR_WS_OPEN) { lobby_open = true; lobby_asked = 0; }
        else if (e.kind == NR_WS_TEXT && e.text) TakeRooms(e.text);
        else { lobby = 0; lobby_open = false; }
        return;
    }
    switch (e.kind) {
    case NR_WS_OPEN: if (e.id == ws) ws_open = true; break;
    case NR_WS_TEXT: if (e.id == ws && e.text) FromService(e.text); break;
    case NR_WS_CLOSED: if (ws && e.id == ws) ServiceLost(); break;
    case NR_PC_DESC: case NR_PC_CAND: if (pc && e.id == pc && e.text) SignalOut(e.kind == NR_PC_DESC, e.text); break;
    case NR_PC_STATE:
        if (!pc || e.id != pc) break;
        if (up && (e.value == 4 || e.value == 5)) Gone(e.value == 4 ? "the connection failed" : "the connection closed");
        else if (!up && e.value == 4) {
            if (how.host) { ClosePc(); seat = 0; phase = Phase::Waiting; std::fprintf(stderr, "coop: a partner could not connect\n"); }
            else TryAgain("Your partner's game could not be reached.", 3);
        }
        break;
    case NR_CH_OPEN:
        if (!pc || e.id != pc) break;
        channel_open[e.value & 1] = true;
        if (channel_open[0] && channel_open[1] && !up) {
            up = true;
            ever_linked = true;
            phase = Phase::Linked;
            heard = kept = stats_at = Now();
            ++partners;
            states_in = states_out = states_missed = last_number = 0;
            trouble.clear();
            char route[16];
            int rtt = -1;
            nr_pc_route(pc, route, sizeof route, &rtt);
            std::fprintf(stderr, "coop: linked with a partner (connected in %.0f ms, %s)\n", 1000 * (heard - pc_at),
                         !std::strcmp(route, "relay") ? "through the private relay" : route[0] ? "directly" : "?");
            if (!how.host) {
                nr_pc_send(pc, 0, (std::string(1, Hello) + how.token).data(), static_cast<int>(how.token.size() + 1));   // (first of all)
                CloseService();   // (the service's part is done: the seat is free again)
            } else {
                RoomState(true);
                if (heard < reserved_until) hello_due = heard + 10;
            }
        }
        break;
    case NR_CH_CLOSED: if (pc && e.id == pc && e.value == 0 && up) Gone("the connection closed"); break;
    case NR_CH_MSG:
        if (!pc || e.id != pc || !e.data || e.len < 1) break;   // (also before both channels are open: a hello may come first)
        heard = Now();
        if (e.value == 1) FromPartnerPlay(e.data, e.len);
        else FromPartnerCtrl(e.data, e.len);
        break;
    }
}

void Tick() {   // under lock, every few ms
    const double now = Now();
    while (!late.empty() && late.front().at <= now) {
        if (pc && up) nr_pc_send(pc, late.front().channel, late.front().data.data(), static_cast<int>(late.front().data.size()));
        late.pop_front();
    }
    if (now - rooms_wanted < 3) {   // the list of open games, while the launcher shows it
        if (!lobby && now - lobby_made > 5) {
            lobby_made = now;
            lobby_open = false;
            lobby = nr_ws_open((service + "/v1/lobby?game=" + GameId + "&proto=" + std::to_string(Proto)).c_str());
        }
        if (lobby && lobby_open && now - lobby_asked > 4) { lobby_asked = now; nr_ws_send(lobby, "{\"t\":\"list\"}"); }
    } else if (lobby) {
        nr_ws_close(lobby);
        lobby = 0;
        lobby_open = false;
    }
    if (phase == Phase::Off || phase == Phase::Failed) return;
    if (up) {
        if (now - heard > Silent) { Gone("nothing heard from them"); return; }
        if (hello_due && now > hello_due) { Refuse("no word from them on connecting"); return; }
        if (now - kept >= KeepAlive) { kept = now; Put(0, std::string(1, Alive)); }
        if (now - stats_at >= 30) {
            char route[16];
            int rtt = -1;
            nr_pc_route(pc, route, sizeof route, &rtt);
            std::fprintf(stderr, "coop: link: %s, round trip %d ms; shown %u times here, %u there, %u lost on the way\n",
                         !std::strcmp(route, "relay") ? "through the private relay" : "directly", rtt, states_in, states_out, states_missed);
            stats_at = now;
            states_in = states_out = states_missed = 0;
        }
    }
    if (how.host) {
        if (phase == Phase::Opening && !created && now - ws_at > 15) { Fail("The room service did not answer. Is the internet connection up?"); return; }
        if (phase == Phase::Connecting && !up && now - pc_at > Attempt) {
            ClosePc(); seat = 0; phase = Phase::Waiting;
            std::fprintf(stderr, "coop: a partner could not connect in %.0f s\n", Attempt);
        }
        if (created && !ws && now >= retry_at) {   // back on the room, with its token
            if (now - lost_at > 55) {
                created = false;
                if (up) std::fprintf(stderr, "coop: the room service's connection is lost: no one new can join\n");
                else Fail("The connection to the room service was lost: host again.");
                return;
            }
            retry_at = now + 5;
            OpenService("/v1/host/" + code + "?token=" + token + "&proto=" + std::to_string(Proto));
        }
        return;
    }
    if (phase == Phase::Looking && !ws && now >= join_at) OpenService("/v1/join/" + code + "?proto=" + std::to_string(Proto));
    else if (phase == Phase::Looking && ws && now - ws_at > 15) TryAgain("The room service did not answer. Is the internet connection up?", 3);
    else if (phase == Phase::Connecting && !up && now - pc_at > Attempt) TryAgain("Your partner's game could not be reached.", 3);
}

void Run() {
    while (!stopping) {
        const std::intptr_t wake = nr_wake_socket();
        if (wake >= 0) {
            fd_set f;
            FD_ZERO(&f);
#ifdef _WIN32
            FD_SET(static_cast<SOCKET>(wake), &f);
#else
            FD_SET(static_cast<int>(wake), &f);
#endif
            timeval wait{0, 4000};
            select(static_cast<int>(wake) + 1, &f, nullptr, nullptr, &wait);
            nr_wake_drain();
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        NrEvent e;
        while (nr_next(&e)) {
            {
                const std::lock_guard<std::mutex> guard(lock);
                Event(e);
            }
            std::free(e.text);
            std::free(e.data);
        }
        const std::lock_guard<std::mutex> guard(lock);
        Tick();
    }
}

// The thread runs from the first use (a link, or the list of open games) to the program's end
void EnsureThread() {
    if (runner) return;
    static const bool ends = [] {
        return std::atexit([] {
                   stopping = true;
                   if (runner) { runner->join(); delete runner; runner = nullptr; }
                   nr_shutdown();   // (the library's threads stop before it is torn down)
               }) == 0;
    }();
    (void)ends;
    stopping = false;
    runner = new std::thread(Run);
}

}   // namespace

bool coop_net_available() { return nr_available(); }

std::vector<CoopRoom> coop_net_rooms() {
    if (!nr_available()) return {};
    const std::lock_guard<std::mutex> guard(lock);
    if (service.empty()) {
        const char* other = std::getenv("PWR_COOP_SERVICE");
        service = other && *other ? other : ServiceDefault;
    }
    rooms_wanted = Now();
    EnsureThread();
    return rooms;
}

void coop_net_coming_back(const std::string& token) {
    const std::lock_guard<std::mutex> guard(lock);
    if (up && !how.host) Put(0, std::string(1, Reserve) + token);
}

std::string coop_net_clean_code(const std::string& typed) {
    std::string out;
    for (const char c : typed) {
        if (c == ' ' || c == '-' || c == '\t') continue;
        const char upper = (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
        if (!std::strchr(CodeChars, upper) || upper == '\0') return "";
        out += upper;
    }
    return out.size() == CodeLength ? out : "";
}

bool coop_net_open(const CoopLink& link) {
    coop_net_close();
    if (link.local) {
        const std::lock_guard<std::mutex> guard(lock);
        how = link;
        trouble.clear();
        up = false;
        phase = Phase::Waiting;
        return true;
    }
    if (!nr_available()) { std::fprintf(stderr, "coop: online co-op is not in this build (no tools/build_netdeps.sh libraries)\n"); return false; }
    const std::string joining = link.host ? "" : coop_net_clean_code(link.code);
    if (!link.host && joining.empty()) { std::fprintf(stderr, "coop: that is no join code\n"); return false; }
    const std::lock_guard<std::mutex> guard(lock);
    how = link;
    if (const char* d = std::getenv("MSR_COOP_DIRECT"); d && *d == '1') how.direct = true;
    const char* other = std::getenv("PWR_COOP_SERVICE");
    service = other && *other ? other : ServiceDefault;
    lag_ms = loss_percent = 0;
    if (const char* lag = std::getenv("PWR_COOP_LAG")) {
        lag_ms = std::atoi(lag);
        if (const char* colon = std::strchr(lag, ':')) loss_percent = std::atoi(colon + 1);
    }
    trouble.clear();
    code = joining;
    token.clear();
    created = ever_linked = false;
    lost_at = retry_at = join_at = 0;
    seat = 0;
    reserved_until = hello_due = 0;
    ClosePc();
    messages.clear(); services.clear(); states.clear(); assembling.clear();
    if (link.host) {
        phase = Phase::Opening;
        OpenService(std::string("/v1/host?game=") + GameId + "&proto=" + std::to_string(Proto));
        if (!ws) { phase = Phase::Off; std::fprintf(stderr, "coop: the room service cannot be reached\n"); return false; }
    } else {
        phase = Phase::Looking;
    }
    std::fprintf(stderr, "coop: %s%s%s\n", link.host ? "hosting: opening a game on the room service" : ("joining game " + Code2()).c_str(),
                 how.direct ? ", a direct connection allowed" : "", lag_ms ? " (test: what goes from here is late)" : "");
    EnsureThread();
    return true;
}

void coop_net_close() {
    bool linked;
    {
        const std::lock_guard<std::mutex> guard(lock);
        if (phase == Phase::Off) return;
        if (how.local) {
            up = false;
            phase = Phase::Off;
            how = {};
            backlog.clear();
            trouble.clear();
            return;
        }
        linked = up;
        if (linked) Put(0, std::string(1, Bye));
    }
    // what is still on its way first: an item taken just before the game ends is the partner's too
    if (linked) {
        const double until = Now() + 0.5 + lag_ms / 1000.0;
        while (Now() < until) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            const std::lock_guard<std::mutex> guard(lock);
            if (late.empty() && Now() > until - 0.5) break;
        }
    }
    const std::lock_guard<std::mutex> guard(lock);
    ClosePc();
    CloseService();
    late.clear();
    reserved_until = hello_due = 0;
    phase = Phase::Off;
    created = false;
    code.clear();
    trouble.clear();
}

bool coop_net_local() {
    const std::lock_guard<std::mutex> guard(lock);
    return how.local && phase != Phase::Off;
}

bool coop_net_linked() {
    const std::lock_guard<std::mutex> guard(lock);
    Pump();
    return up && Now() - heard < Silent;
}

unsigned coop_net_partner() {
    const std::lock_guard<std::mutex> guard(lock);
    return partners;
}

std::string coop_net_code() {
    const std::lock_guard<std::mutex> guard(lock);
    return how.host && created ? code : std::string();
}

bool coop_net_failed() {
    const std::lock_guard<std::mutex> guard(lock);
    return phase == Phase::Failed;
}

std::string coop_net_status() {
    const std::lock_guard<std::mutex> guard(lock);
    switch (phase) {
    case Phase::Off: return "Off";
    case Phase::Failed: return trouble;
    case Phase::Linked: {
        if (how.local) return "Linked with the other player on this computer";
        char route[16], text[96];
        int rtt = -1;
        nr_pc_route(pc, route, sizeof route, &rtt);
        std::snprintf(text, sizeof text, "Linked with your partner %s", std::strcmp(route, "relay") ? "directly" : "through the private relay");
        std::string out = text;
        if (rtt >= 0) out += ", " + std::to_string(rtt) + " ms";
        return out;
    }
    case Phase::Opening: return "Opening your game to a partner...";
    default: break;
    }
    if (how.local) return "Waiting for the other player's game";
    if (how.host) return phase == Phase::Connecting ? "Your partner is connecting..."
                         : Now() < reserved_until ? "Waiting for your partner's game to start"
                                                  : "Waiting for your partner";
    if (!trouble.empty()) return trouble + " Trying again...";
    return phase == Phase::Connecting ? "Connecting to your partner's game..." : "Looking for your partner's game...";
}

void coop_net_send(const void* data, int size) {
    const std::lock_guard<std::mutex> guard(lock);
    if (!up || size <= 0) return;
    ++states_out;
    if (loss_percent > 0 && static_cast<int>(dice() % 100) < loss_percent) return;
    Put(1, std::string(static_cast<const char*>(data), static_cast<std::size_t>(size)));
}

int coop_net_receive(void* data, int size) {
    const std::lock_guard<std::mutex> guard(lock);
    Pump();
    if (states.empty()) return 0;
    const std::string next = std::move(states.front());
    states.pop_front();
    const int n = std::min(size, static_cast<int>(next.size()));
    std::memcpy(data, next.data(), n);
    return n;
}

void coop_net_say(const std::string& message) {
    const std::lock_guard<std::mutex> guard(lock);
    if (!up || message.size() > LongestMessage) return;
    if (message.size() <= PartSize) { Put(0, std::string(1, Whole) + message); return; }
    for (std::size_t at = 0; at < message.size(); at += PartSize) {
        const bool last = at + PartSize >= message.size();
        Put(0, std::string(1, last ? Last : Part) + message.substr(at, PartSize));
    }
}

bool coop_net_hear(std::string& message, bool service) {
    const std::lock_guard<std::mutex> guard(lock);
    Pump();
    std::deque<std::string>& from = service ? services : messages;
    if (from.empty()) return false;
    message = std::move(from.front());
    from.pop_front();
    return true;
}
