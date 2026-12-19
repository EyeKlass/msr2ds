// Online co-op (work in progress): two players, each in their own game, who see each other and share their progress.
//
// Everything here runs on the game's own thread, once a frame, at the frame limiter's entry (a call hook,
// dispatch.cpp): the game's functions can be called from there as the cheats do (cheats.cpp msr_game_hook). The parts:
// coop_game.cpp (the way into the game), coop_partner.cpp (the partner's Samus), coop_progress.cpp (items, Metroids,
// events), coop_fight.cpp (shots, the enemies' life), coop_net.cpp (the link).
//
// PWR_COOP_HOST=1, PWR_COOP_JOIN=1 (tests only): a pair through the room service; the host writes its code to
// PWR_COOP_CODE_FILE, the one joining waits for it there. PWR_COOP_DIRECT=1: a direct connection allowed (coop_net.cpp).
// PWR_COOP_PUBLIC=<name>: the tests' host is in the list of open games under that name. PWR_COOP_JOIN_DELAY=<s>: a game
// started by the launcher to join links that much later (the place its host keeps for it).
// PWR_COOP_TIMES=1 (tests only): what the co-op costs the game's thread. PWR_COOP_OFF=1: none of it, not even its hooks.
// PWR_COOP_CONSOLE=<file> (tests only): when the file is there, its lines run on the game's thread, the results go to the
// log and to <file>.out, and the file is removed:
//   lua <code>               its value, or the error
//   call <address> <args>    a function of the game: numbers (hex), f1.5 (a float, in s0..), "text" (a C string),
//                            $text (an interned string's pointer), &text (the address of one), *address (a word there)
//   peek <address> [words], poke <address> <word>
//   enemies, foes, actors    the area's enemies with their life; who drives which (coop_foes.cpp); everything in the level
//   store [which]            the game's store of lasting progress (coop_progress.cpp), or the checkpoint's 1, the save's 2
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <sstream>
#include "msr.h"
#include "coop_game.h"
#include "coop_net.h"
#include "coop_menu.h"

using namespace coop;

namespace {

// ---- the test console ----
const char* console = nullptr;

std::string RunLine(CPU* c, const std::string& line) {
    std::istringstream in(line);
    std::string verb;
    in >> verb;
    char text[64];
    if (verb == "lua") {
        std::string code;
        std::getline(in, code);
        return Lua(c, code);
    }
    if (verb == "store") {   // store [which]: every value, hashes for names; a line for all, values parted by tabs
        int which = 0;
        in >> which;
        return StoreText(which);
    }
    if (verb == "enemies") return EnemyText();
    if (verb == "foes") return FoeText();
    if (verb == "actors") return ActorText();
    if (verb == "poke") {
        std::string at_text, word;
        in >> at_text >> word;
        wr32(static_cast<u32>(std::strtoul(at_text.c_str(), nullptr, 16)), static_cast<u32>(std::strtoul(word.c_str(), nullptr, 16)));
        return "written";
    }
    if (verb == "peek") {
        std::string at_text;
        u32 words = 8;
        in >> at_text >> words;
        const u32 at = static_cast<u32>(std::strtoul(at_text.c_str(), nullptr, 16));
        std::string out;
        for (u32 i = 0; i < words && Valid(at + i * 4); ++i) {
            std::snprintf(text, sizeof text, "%s%08x", i ? " " : "", static_cast<unsigned>(rd32(at + i * 4)));
            out += text;
        }
        return out;
    }
    if (verb == "call") {
        std::string word;
        in >> word;
        const u32 function = Rel(static_cast<u32>(std::strtoul(word.c_str(), nullptr, 16)));
        Args args;
        while (in >> std::ws && !in.eof()) {
            if (in.peek() == '"') {
                in.get();
                std::getline(in, word, '"');
                args.r.push_back(PutText(word));
                continue;
            }
            in >> word;
            if (word[0] == 'f' && word.find('.') != std::string::npos) args.s.push_back(std::strtof(word.c_str() + 1, nullptr));
            else if (word[0] == '$') args.r.push_back(Name(c, word.substr(1)));
            else if (word[0] == '&') { u32 slot = 0; Name(c, word.substr(1), &slot); args.r.push_back(slot); }
            else if (word[0] == '*') args.r.push_back(rd32(Rel(static_cast<u32>(std::strtoul(word.c_str() + 1, nullptr, 16)))));
            else args.r.push_back(static_cast<u32>(std::strtoul(word.c_str(), nullptr, 16)));
        }
        std::snprintf(text, sizeof text, "%08x", static_cast<unsigned>(CallGame(c, function, args)));
        return text;
    }
    return "?";
}

void ConsoleTick(CPU* c) {
    std::FILE* f = std::fopen(console, "rb");
    if (!f) return;
    std::string all;
    char piece[4096];
    for (std::size_t n; (n = std::fread(piece, 1, sizeof piece, f)) > 0;) all.append(piece, n);
    std::fclose(f);
    std::remove(console);   // each file is run once
    const std::string out_path = std::string(console) + ".out";
    std::FILE* out = std::fopen((out_path + ".tmp").c_str(), "wb");
    std::istringstream lines(all);
    for (std::string line; std::getline(lines, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const std::string result = RunLine(c, line);
        std::fprintf(stderr, "coop: > %s\ncoop: %s\n", line.substr(0, 300).c_str(), result.substr(0, 300).c_str());
        if (out) std::fprintf(out, "> %s\n%s\n", line.c_str(), result.c_str());
        if (k_abandoned()) break;
    }
    if (out) {
        std::fclose(out);
        std::remove(out_path.c_str());
        std::rename((out_path + ".tmp").c_str(), out_path.c_str());
    }
}

std::string Trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

bool linking = false, available = false;
int echo = 0;
const char* join_file = nullptr;   // (tests: the code to join comes in this file)
CoopLink later;                    // (tests: a link opened later)
double later_at = 0;
// What the menu asked for, done on the game's thread
std::mutex asked_lock;
enum class Ask { Nothing, Open, Stop } asked = Ask::Nothing;
CoopLink asked_link;

void Open(const CoopLink& link) {
    linking = coop_net_open(link);
    ProgressStart(link.host);
    FightReset();
    FoesStart(link.host);
}

void Answer() {
    Ask ask;
    CoopLink link;
    {
        const std::lock_guard<std::mutex> guard(asked_lock);
        ask = asked;
        link = asked_link;
        asked = Ask::Nothing;
    }
    if (ask == Ask::Open) Open(link);
    if (ask == Ask::Stop) coop_net_close();   // (linking stays: the partner's actors are put away)
}

void Tick(CPU* c) {
    const u32 layer = LevelLayer();
    const std::string area = AreaName(layer);
    if (linking) {
        std::string service;
        while (coop_net_hear(service, true)) {   // a partner joining from their launcher asks for the save
            if (service.empty() || static_cast<u8>(service[0]) != SaveRequest) continue;
            coop_net_say(coop_pack_save());
            std::fprintf(stderr, "coop: the save goes to the partner\n");
        }
        static std::string told;
        if (area != told) std::fprintf(stderr, "coop: this player is in %s\n", area.empty() ? "no level" : area.c_str());
        told = area;
        static bool there = false;
        if (const bool now = coop_net_linked(); now != there) { there = now; msr_settings_coop(now); }
        const bool ready = ProgressTick(c, area, layer && Held(PlayerHandle));
        std::string message;
        while (ready && !k_abandoned() && coop_net_hear(message)) {
            if (message.empty()) continue;
            if (static_cast<u8>(message[0]) <= NewsMessage) ProgressMessage(c, message, area);
            else if (static_cast<u8>(message[0]) == LooksMessage) LooksTaken(message);
            else if (static_cast<u8>(message[0]) == GoneMessage) FoesGone(c, message, area);
            else if (static_cast<u8>(message[0]) == BoltMessage) BoltsMessage(message, area);
            else FightMessage(c, message, area);
        }
        if (k_abandoned()) return;
        FightTick(c, area, ready && PartnerHere());
        if (k_abandoned()) return;
        FoesTick(c, layer, area, ready && PartnerHere());
        if (k_abandoned()) return;
        BoltsTick(c, layer, area, ready && PartnerHere());
        if (k_abandoned()) return;
    }
    PartnerTick(c, linking, layer, area);
    LooksTick(linking && coop_net_linked(), coop_net_partner());
}

void Frame(CPU* c) {
    if (console) ConsoleTick(c);
    // A mod that changes the game's code (Randovania's gives items and events another meaning as well) is in place only
    // after the hooks are: looked at on the first frame
    static bool looked = false;
    if (!looked) {
        looked = true;
        if (rt_code_is_modded()) {
            available = linking = false;
            coop_net_close();
            std::fprintf(stderr, "coop: not available: a mod changes the game's code\n");
        }
    }
    if (!available) return;
    if (join_file && !linking) {   // (tests: the host's code, once it is there)
        static int wait = 0;
        if (++wait % 15 == 0) {
            char text[32] = "";
            if (std::FILE* f = std::fopen(join_file, "rb")) { if (!std::fgets(text, sizeof text, f)) text[0] = 0; std::fclose(f); }
            if (const std::string code = coop_net_clean_code(Trimmed(text)); !code.empty()) {
                CoopLink link;
                link.code = code;
                link.direct = std::getenv("PWR_COOP_DIRECT") != nullptr;
                Open(link);
                join_file = nullptr;
            }
        }
    }
    if (later_at && Now() >= later_at) { later_at = 0; Open(later); }
    Answer();
    if (linking) {   // the host's code on the screen once its game is open
        static std::string shown;
        if (const std::string code = coop_net_code(); !code.empty() && code != shown && coop_net_partner() == 0) {
            shown = code;
            msr_state_note_as(("Co-op: your join code is " + code + " (the CO-OP tab)").c_str(),
                              ("Co-op: your join code is " + code.substr(0, 2) + "....").c_str());   // (a log may be shared)
        }
    }
    if ((!linking && echo <= 0) || k_abandoned()) return;
    static const bool timed = std::getenv("PWR_COOP_TIMES") != nullptr;
    const double from = Now();
    Tick(c);
    if (!timed) return;
    static double total = 0, longest = 0, told = 0;
    static int count = 0;
    const double took = Now() - from;
    total += took; longest = std::max(longest, took); ++count;
    if (from - told < 2) return;
    std::fprintf(stderr, "coop: takes %.3f ms a frame, longest %.3f\n", total / count * 1000, longest * 1000);
    told = from; total = longest = 0; count = 0;
}

}   // namespace

extern "C" void msr_coop_install(void) {
    if (std::getenv("PWR_COOP_OFF")) return;   // (tests: what its hooks cost a game without co-op)
    console = std::getenv("PWR_COOP_CONSOLE");
    if (const char* frames = std::getenv("PWR_COOP_ECHO")) echo = std::atoi(frames);
    const char* host = std::getenv("PWR_COOP_HOST");
    const char* join = std::getenv("PWR_COOP_JOIN");
    if (!GameFits()) { std::fprintf(stderr, "coop: not available: a mod changed the game's code, or this release lacks some of it\n"); return; }
    if (!rt_add_call_hook(FrameLimiter, Frame)) { std::fprintf(stderr, "coop: no hook left\n"); return; }
    if (host) {   // (the tests' pair)
        CoopLink link;
        link.host = true;
        link.direct = std::getenv("PWR_COOP_DIRECT") != nullptr;
        if (const char* listed = std::getenv("PWR_COOP_PUBLIC")) { link.listed = true; link.name = listed; }
        Open(link);
    } else if (join) {
        join_file = std::getenv("PWR_COOP_CODE_FILE");
    } else if (const char* role = std::getenv("MSR_COOP"); role && *role) {   // the launcher's (coop_menu.cpp)
        const auto env = [](const char* name) { const char* v = std::getenv(name); return std::string(v ? v : ""); };
        CoopLink link;
        link.host = std::string(role) == "host";
        link.code = env("MSR_COOP_CODE");
        link.listed = env("MSR_COOP_PUBLIC") == "1";
        link.name = env("MSR_COOP_NAME");
        link.token = env("MSR_COOP_TOKEN");
        if (const double delay = std::atof(env("PWR_COOP_JOIN_DELAY").c_str()); delay > 0 && !link.host) { later = link; later_at = Now() + delay; }
        else Open(link);
    }
    PartnerStart(echo);
    FightStart();
    available = true;
}
void coop_game_open(const CoopLink& link) {
    const std::lock_guard<std::mutex> guard(asked_lock);
    asked = Ask::Open;
    asked_link = link;
}
void coop_game_stop() {
    const std::lock_guard<std::mutex> guard(asked_lock);
    asked = Ask::Stop;
}
bool coop_game_available() { return available; }
extern "C" void msr_coop_reset(void) { ProgressReset(); FightReset(); FoesReset(); BoltsReset(); }   // a save state was loaded (state.c)
extern "C" int msr_coop_linked(void) { return linking && coop_net_linked(); }
extern "C" void msr_coop_stop(void) { coop_net_close(); }   // the game ends
