// Online co-op (work in progress): a partner's Samus in this game's level.
//
// Everything here runs on the game's own thread, once a frame, at the frame limiter's entry (a call hook,
// dispatch.cpp): the game's functions can be called from there as the cheats do (cheats.cpp msr_game_hook).
//
// The game (North American addresses, release.h): its script functions run in one Lua state (LuaState); an actor is made
// by its manager from its class's name (SpawnActor), as a level's spawn points do (0x204514).
//
// The partner is an actor of Samus's own class with everything that plays switched off (input, movement, collision,
// weapons, life ...; with them on, a second Samus hung the game in its collision code), so it only shows: each frame it
// gets the position, the facing and the pose of the partner's Samus. A pose is her model's 28 bones, each a matrix
// relative to its parent (the model's skeleton, +0xB4), so aiming, melee and every blend come over as they looked.
//
// The Morph Ball is another actor of the game's, shown in Samus's place, so the partner has two as well. Each player
// sends what it shows once a game frame (coop_net.h); the other shows it a tenth of a second late, in between the two
// states around that moment, so a late or lost datagram does not make the partner jerk. In another area, the partner is
// hidden.
//
// PWR_COOP_HOST=<port>, PWR_COOP_JOIN=<port> (tests only): two copies on this computer.
// PWR_COOP_ECHO=<frames> (tests only): the partner repeats Samus that many frames later, beside her.
//
// PWR_COOP_CONSOLE=<file> (tests only): when the file is there, its lines run on the game's thread, the results go to the
// log and to <file>.out, and the file is removed:
//   lua <code>               its value, or the error
//   call <address> <args>    a function of the game: numbers (hex), f1.5 (a float, in s0..), "text" (a C string),
//                            $text (an interned string's pointer), &text (the address of one)
//   peek <address> [words]
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <sstream>
#include <string>
#include <vector>
#include "common/common_types.h"
#include "msr.h"
#include "coop_net.h"
#include "cpu.h"
#include "release.h"
extern "C" {
#include "kernel.h"
}

namespace {

constexpr GameAddr FrameLimiter{0x13FDC4};   // once a frame on the game's thread: the stub that jumps to the limiter (0x156450)
constexpr GameAddr LuaStateAt{0x706390};     // the game's Lua state
constexpr GameAddr LuaDoString{0x223064};    // (state, text): 0 when it ran
constexpr GameAddr LuaGetField{0x15C150}, LuaToLString{0x1C3E88}, LuaSetTop{0x142254};
constexpr GameAddr MakeName{0x1B2D94};       // (&out, text): the interned string, one more reference to it
constexpr GameAddr DropName{0x1B3180};       // (&name): the reference given back

constexpr GameAddr GamePointer{0x76F314};    // the game object
constexpr u32 SamusHandle = 0xF0, BallHandle = 0xF4, PlayerHandle = 0xFC;   // in it, handles (object at +8): Samus, her
                                                                           // Morph Ball, the one of them in play
constexpr u32 GameLayer = 0x318, LayerName = 0x0C;   // the level's layer; its name is the area's
constexpr GameAddr FindActor{0x1C5E0C}, FindFlags{0x705100};   // (game, &name, &flags): the actor, 0 if none
constexpr GameAddr ActorEnable{0x1B9B64};    // (actor, shown)
constexpr GameAddr SpawnerAt{0x76F260}, SpawnActor{0x1C8540};   // (spawner, name, &class, &flags): the actor
constexpr GameAddr SpawnFlags{0x706AF4};     // the flags a spawn point gives
constexpr GameAddr LayerAdd{0x1D7F6C};       // (layer, actor)
constexpr GameAddr SetPosition{0x1D73E0}, SetAngles{0x1D7200};   // (actor, &vector, 0), (actor, &vector)
constexpr GameAddr ModelVtable{0x6DC880};    // a Samus model component's
constexpr u32 EntityLayer = 0x60, EntityMatrix = 0x64, EntityModel = 0x160;   // the matrix: 3 rows of 4
constexpr u32 ModelInstance = 0x30, InstanceSkeleton = 0xF0, SkeletonBones = 0xB4, BoneStride = 0x40;
constexpr u32 SkeletonData = 0x44, DataBones = 0x3C;   // the skeleton's definition: a count first
// The skeleton's update (skeleton, force, seconds in s0) advances its animation unless SkeletonHeld, writes the pose it
// gives into the bone matrices if AnimatorDirty (or the rest pose, AnimatorReset), then makes the bones' places in the
// model and the skin's matrices from them unless the bone table says they are made (TableMade)
constexpr GameAddr SkeletonUpdate{0x1D54F4};
constexpr u32 SkeletonAnimator = 0xAC, SkeletonHeld = 0x2C0, AnimatorDirty = 0x38, AnimatorReset = 0x8C,
              TableMade = 0x28;

constexpr u32 LuaGlobals = 0xFFFFD8EE;       // LUA_GLOBALSINDEX

// Guest memory of the port's own, past the threads' TLS blocks: text and small structures passed to the game
constexpr u32 Scratch = 0x1FFA0000, ScratchSize = 0x10000;
u32 scratch_at = 0;

u32 Put(const void* data, u32 size) {
    const u32 need = (size + 7) & ~7u;
    if (need > ScratchSize) return 0;
    if (scratch_at + need > ScratchSize) scratch_at = 0;
    const u32 at = Scratch + scratch_at;
    scratch_at += need;
    for (u32 i = 0; i < size; ++i) wr8(at + i, static_cast<const u8*>(data)[i]);
    return at;
}
u32 PutText(const std::string& text) { return Put(text.c_str(), static_cast<u32>(text.size()) + 1); }

bool Valid(u32 address) { return address >= 0x00100000 && k_region_state(address) != 0; }
std::string Text(u32 at, u32 limit = 4096) {
    std::string text;
    for (u32 i = 0; i < limit && at; ++i) {
        const char c = static_cast<char>(rd8(at + i));
        if (!c) break;
        text += c;
    }
    return text;
}

struct Args {
    std::vector<u32> r;
    std::vector<float> s;
};
// A function of the game called from the hook; its r0. The caller's registers are put back after it.
u32 CallGame(CPU* c, u32 function, const Args& args) {
    const CPU saved = *c;
    u32 sp = (c->r[13] - 0x80) & ~7u;
    const u32 extra = args.r.size() > 4 ? static_cast<u32>(args.r.size()) - 4 : 0;
    sp = (sp - extra * 4) & ~7u;
    for (u32 i = 0; i < args.r.size(); ++i) {
        if (i < 4) c->r[i] = args.r[i];
        else wr32(sp + (i - 4) * 4, args.r[i]);
    }
    for (std::size_t i = 0; i < args.s.size() && i < 16; ++i) std::memcpy(&c->s[i], &args.s[i], 4);
    c->r[13] = sp;
    c->r[14] = EXIT_MAGIC;
    c->r[15] = function & ~1u;
    c->thumb = function & 1;
    rt_run(c);
    const u32 result = c->r[0];
    *c = saved;
    return result;
}

u32 Name(CPU* c, const std::string& text, u32* slot = nullptr) {
    const u32 zero = 0, at = Put(&zero, 4);
    CallGame(c, MakeName, {{at, PutText(text)}, {}});
    if (slot) *slot = at;
    return rd32(at);
}

// Runs Lua in the game's state; its value as text
std::string Lua(CPU* c, const std::string& code) {
    const u32 state = rd32(LuaStateAt);
    if (!Valid(state)) return "no Lua state";
    const std::string wrapped = "local f, e = loadstring([==[" + code + "]==])\n"
                                "if f then local ok, r = pcall(f) COOP_OUT = (ok and '' or 'error: ') .. tostring(r)\n"
                                "else COOP_OUT = 'error: ' .. tostring(e) end";
    if (CallGame(c, LuaDoString, {{state, PutText(wrapped)}, {}}) != 0) return "error: did not run";
    CallGame(c, LuaGetField, {{state, LuaGlobals, PutText("COOP_OUT")}, {}});
    const std::string out = Text(CallGame(c, LuaToLString, {{state, 0xFFFFFFFFu, 0}, {}}));
    CallGame(c, LuaSetTop, {{state, 0xFFFFFFFEu}, {}});
    return out;
}

// ---- Samus as she is shown ----
constexpr u32 MaxBones = CoopMaxBones;   // (her suits have 28)
struct Pose {
    bool ball = false;
    std::array<float, 3> position{};
    float yaw = 0;
    u32 bones = 0;
    std::array<std::array<float, 12>, MaxBones> bone{};
};

float Rf(u32 a) { const u32 w = rd32(a); float f; std::memcpy(&f, &w, 4); return f; }
void Wf(u32 a, float f) { u32 w; std::memcpy(&w, &f, 4); wr32(a, w); }

u32 Held(u32 offset) {   // the actor behind one of the game object's handles
    const u32 game = Valid(GamePointer) ? rd32(GamePointer) : 0;
    const u32 handle = Valid(game + offset) ? rd32(game + offset) : 0;
    return Valid(handle + 8) ? rd32(handle + 8) : 0;
}
u32 LevelLayer() {
    const u32 game = Valid(GamePointer) ? rd32(GamePointer) : 0;
    const u32 layer = Valid(game + GameLayer) ? rd32(game + GameLayer) : 0;
    return Valid(layer + LayerName) ? layer : 0;
}
// The area's name (s010_area1), empty without one
std::string AreaName(u32 layer) {
    const u32 name = layer ? rd32(layer + LayerName) : 0;
    const u32 text = Valid(name) ? rd32(name) : 0;
    return Valid(text) ? Text(text, 64) : "";
}
u32 Hash(const std::string& text) {
    u32 h = 2166136261u;
    for (const char c : text) h = (h ^ static_cast<u8>(c)) * 16777619u;
    return h;
}

// The bone matrices of an actor's model; 0 without one
u32 Bones(u32 actor, u32* count, u32* owner = nullptr) {
    const u32 model = Valid(actor + EntityModel) ? rd32(actor + EntityModel) : 0;
    if (!Valid(model) || rd32(model) != ModelVtable) return 0;
    const u32 instance = rd32(model + ModelInstance);
    const u32 skeleton = Valid(instance + InstanceSkeleton) ? rd32(instance + InstanceSkeleton) : 0;
    const u32 data = Valid(skeleton + SkeletonBones) ? rd32(skeleton + SkeletonData) : 0;
    const u32 table = Valid(data + DataBones) ? rd32(data + DataBones) : 0;
    const u32 matrices = Valid(skeleton + SkeletonBones) ? rd32(skeleton + SkeletonBones) : 0;
    *count = Valid(table) ? rd32(table) : 0;
    if (owner) *owner = skeleton;
    return *count && *count <= MaxBones && Valid(matrices) && Valid(matrices + *count * BoneStride - 4) ? matrices : 0;
}

bool ReadPose(u32 actor, Pose& pose) {
    const u32 bones = Bones(actor, &pose.bones);
    if (!bones) return false;
    const u32 m = actor + EntityMatrix;
    pose.position = {Rf(m + 12), Rf(m + 28), Rf(m + 44)};
    pose.yaw = std::atan2(Rf(m + 8), Rf(m + 40));
    for (u32 i = 0; i < pose.bones; ++i)
        for (u32 k = 0; k < 12; ++k) pose.bone[i][k] = Rf(bones + i * BoneStride + k * 4);
    return std::isfinite(pose.position[0]) && std::isfinite(pose.position[1]) && std::isfinite(pose.yaw);
}

// ---- the partner's actors ----
struct Puppet {
    const char* name;
    const char* kind;
    u32 actor = 0;
    int shown = -1;
};
Puppet puppets[2] = {{"CoopPartner", "samus"}, {"CoopPartnerBall", "morphball"}};

// The actor, found by its name each frame: a level loaded, or a save state, may have taken it away or put it elsewhere
bool Find(CPU* c, Puppet& p) {
    u32 slot = 0;
    Name(c, p.name, &slot);
    const u32 actor = CallGame(c, FindActor, {{rd32(GamePointer), slot, FindFlags}, {}});
    CallGame(c, DropName, {{slot}, {}});
    if (actor != p.actor) p.shown = -1;
    p.actor = Valid(actor) ? actor : 0;
    return p.actor != 0;
}

bool Make(CPU* c, Puppet& p, u32 layer) {
    const u32 spawner = rd32(SpawnerAt);
    if (!Valid(spawner)) return false;
    u32 kind = 0;
    Name(c, p.kind, &kind);
    const u32 actor = CallGame(c, SpawnActor, {{spawner, Name(c, p.name), kind, SpawnFlags}, {}});
    if (!Valid(actor)) return false;
    Lua(c, std::string("for _, n in ipairs({'INPUT','MOVEMENT','COLLISION','GRAB','FIRE','GUN','AIM','ABILITY','SPECIALENERGY',"
                       "'PHASEDISPLACEMENT','DAMAGE','LIFE','ADNSCANNERUSER','BABYHATCHLINGCREATION','SCRIPT','INVENTORY',"
                       "'ANIMATION'}) do if Game.HasEntityComponent('") + p.name +
               "', n) then Game.DisableEntityComponent('" + p.name + "', n) end end");
    CallGame(c, LayerAdd, {{layer, actor}, {}});
    p.actor = actor;
    p.shown = -1;
    std::fprintf(stderr, "coop: the partner's %s is actor %08x\n", p.kind, static_cast<unsigned>(actor));
    return true;
}

void Show(CPU* c, Puppet& p, bool shown) {
    if (!p.actor || p.shown == shown) return;
    CallGame(c, ActorEnable, {{p.actor, shown}, {}});
    p.shown = shown;
}

void SetPose(CPU* c, u32 actor, const Pose& pose) {
    CallGame(c, SetPosition, {{actor, Put(pose.position.data(), 12), 0}, {}});
    const float angles[3] = {0, pose.yaw, 0};
    CallGame(c, SetAngles, {{actor, Put(angles, 12)}, {}});
    u32 count = 0, skeleton = 0;
    const u32 bones = Bones(actor, &count, &skeleton);
    if (!bones || count != pose.bones) return;
    for (u32 i = 0; i < count; ++i)
        for (u32 k = 0; k < 12; ++k) Wf(bones + i * BoneStride + k * 4, pose.bone[i][k]);
    wr8(skeleton + SkeletonHeld, 1);
    if (const u32 animator = rd32(skeleton + SkeletonAnimator); Valid(animator + AnimatorReset)) {
        wr8(animator + AnimatorDirty, 0);
        wr8(animator + AnimatorReset, 0);
    }
    wr8(rd32(rd32(skeleton + SkeletonData) + DataBones) + TableMade, 0);
    CallGame(c, SkeletonUpdate, {{skeleton, 1}, {0.f}});
}

// The partner as `pose` has it, or not at all
void ShowPartner(CPU* c, u32 layer, const Pose* pose) {
    for (Puppet& p : puppets) {
        const bool wanted = pose && pose->ball == (&p == &puppets[1]);
        if (!Find(c, p) && (!wanted || !Make(c, p, layer))) continue;
        Show(c, p, wanted);
        if (wanted) SetPose(c, p.actor, *pose);
    }
}

// This player as shown now; false outside play
bool ReadPlayer(Pose& pose) {
    const u32 player = Held(PlayerHandle);
    if (!player) return false;
    pose.ball = player == Held(BallHandle);
    return (pose.ball || player == Held(SamusHandle)) && ReadPose(player, pose);
}

// ---- over the link ----
double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

constexpr double Late = 0.1;         // the partner is shown so many seconds late
constexpr float Jump = 400.f;        // a move this far between two states is a door or a teleport: not smoothed
struct State { double at; u32 number, area; bool in_play; Pose pose; };
std::deque<State> states;            // the partner's, oldest first, by its clock
double clock_offset = 0;             // this computer's clock less the partner's, at the quickest datagram lately
bool clock_known = false;
u32 sent = 0;

s16 Pack(float value, float unit) {
    const float v = std::round(value * unit);
    return static_cast<s16>(std::clamp(v, -32767.f, 32767.f));
}

constexpr double SendEvery = 1 / 61.;   // at most 60 a second, whatever the frame rate

void Send(u32 area, const Pose* pose) {
    static double next = 0;
    const double now = Now();
    if (now < next) return;
    next = std::max(next + SendEvery, now - SendEvery);
    std::array<u8, CoopMaxDatagram> data{};
    CoopPlayer player{};
    std::memcpy(player.header.magic, CoopMagic, 4);
    player.header.version = CoopVersion;
    player.header.kind = CoopState;
    player.header.number = ++sent;
    player.header.time_ms = static_cast<u32>(static_cast<unsigned long long>(Now() * 1000.0));
    int size = sizeof player;
    if (pose) {
        player.area = area;
        player.flags = CoopInPlay | (pose->ball ? CoopBall : 0);
        player.bones = static_cast<u8>(pose->bones);
        for (int i = 0; i < 3; ++i) player.position[i] = pose->position[i];
        player.yaw = pose->yaw;
        for (u32 i = 0; i < pose->bones; ++i)
            for (u32 k = 0; k < 12; ++k, size += 2) {
                const s16 v = Pack(pose->bone[i][k], k % 4 == 3 ? CoopOffsetUnit : CoopTurnUnit);
                std::memcpy(data.data() + size, &v, 2);
            }
    }
    player.header.size = static_cast<u16>(size);
    std::memcpy(data.data(), &player, sizeof player);
    coop_net_send(data.data(), size);
}

// A datagram is checked before any of it is used: it comes from another computer
bool Parse(const u8* data, int size, State& state) {
    CoopPlayer player;
    if (size < static_cast<int>(sizeof player)) return false;
    std::memcpy(&player, data, sizeof player);
    if (player.header.kind != CoopState || player.header.size != size) return false;
    state.number = player.header.number;
    state.at = player.header.time_ms / 1000.0;
    state.in_play = (player.flags & CoopInPlay) != 0;
    state.area = player.area;
    if (!state.in_play) return true;
    if (player.bones > MaxBones || size != static_cast<int>(sizeof player) + player.bones * 12 * 2) return false;
    Pose& pose = state.pose;
    pose.ball = (player.flags & CoopBall) != 0;
    pose.bones = player.bones;
    for (int i = 0; i < 3; ++i) {
        pose.position[i] = player.position[i];
        if (!(std::fabs(pose.position[i]) < 1e6f)) return false;
    }
    pose.yaw = player.yaw;
    if (!(std::fabs(pose.yaw) < 100.f)) return false;
    int at = sizeof player;
    for (u32 i = 0; i < pose.bones; ++i)
        for (u32 k = 0; k < 12; ++k, at += 2) {
            s16 v;
            std::memcpy(&v, data + at, 2);
            pose.bone[i][k] = v / (k % 4 == 3 ? CoopOffsetUnit : CoopTurnUnit);
        }
    return true;
}

void Receive() {
    std::array<u8, 2048> data;
    while (const int size = coop_net_receive(data.data(), static_cast<int>(data.size()))) {
        State state{};
        if (!Parse(data.data(), size, state)) continue;
        if (!states.empty() && static_cast<s32>(state.number - states.back().number) <= 0) {
            // late or twice; far behind: the partner's game was started again
            if (static_cast<s32>(states.back().number - state.number) < 1000) continue;
            states.clear();
            clock_known = false;
        }
        const double offset = Now() - state.at;
        // the quickest datagram says how far the clocks are apart; followed slowly the other way, as clocks drift
        if (!clock_known || offset < clock_offset || offset - clock_offset > 2) clock_offset = offset;
        else clock_offset += (offset - clock_offset) * .002;
        clock_known = true;
        states.push_back(state);
        while (states.size() > 120) states.pop_front();
    }
}

Pose Between(const Pose& a, const Pose& b, float t) {
    const float dx = b.position[0] - a.position[0], dy = b.position[1] - a.position[1];
    if (a.ball != b.ball || a.bones != b.bones || dx * dx + dy * dy > Jump * Jump) return t < 1 ? a : b;
    Pose pose = b;
    for (int i = 0; i < 3; ++i) pose.position[i] = a.position[i] + (b.position[i] - a.position[i]) * t;
    pose.yaw = a.yaw + std::remainder(b.yaw - a.yaw, 2 * 3.14159265f) * t;
    for (u32 i = 0; i < pose.bones; ++i)
        for (u32 k = 0; k < 12; ++k) pose.bone[i][k] = a.bone[i][k] + (b.bone[i][k] - a.bone[i][k]) * t;
    return pose;
}

// The partner at this moment less Late; false when it is not in this area
bool PartnerNow(u32 area, Pose& pose) {
    if (!coop_net_linked()) states.clear();
    if (states.empty()) return false;
    const double at = Now() - clock_offset - Late;
    while (states.size() > 1 && states[1].at <= at) states.pop_front();
    const State& a = states.front();
    if (!a.in_play || a.area != area) return false;
    pose = a.pose;
    if (states.size() > 1 && states[1].in_play && states[1].area == area && states[1].at > a.at && at > a.at)
        pose = Between(a.pose, states[1].pose, static_cast<float>((at - a.at) / (states[1].at - a.at)));
    return true;
}

bool linking = false;
int echo = 0;
std::deque<Pose> echoes;

void PartnerTick(CPU* c) {
    const u32 layer = LevelLayer();
    const std::string area = AreaName(layer);
    Pose mine, theirs;
    const bool playing = !area.empty() && ReadPlayer(mine);
    if (linking) {
        static std::string told;
        if (area != told) std::fprintf(stderr, "coop: this player is in %s\n", area.empty() ? "no level" : area.c_str());
        told = area;
        Receive();
        Send(Hash(area), playing ? &mine : nullptr);
        if (!layer || !playing) return;
        const bool here = PartnerNow(Hash(area), theirs);
        ShowPartner(c, layer, here ? &theirs : nullptr);
        static const bool trace = std::getenv("PWR_COOP_TRACE") != nullptr;   // (tests: how smoothly the partner moves)
        if (trace && here)
            std::fprintf(stderr, "coop: at %.2f ms partner %.3f %.3f%s, %d states held, me %.3f\n", Now() * 1000,
                         theirs.position[0], theirs.position[1], theirs.ball ? " ball" : "", static_cast<int>(states.size()),
                         mine.position[0]);
        return;
    }
    if (!playing) { echoes.clear(); return; }
    echoes.push_back(mine);
    if (static_cast<int>(echoes.size()) <= echo) return;
    while (static_cast<int>(echoes.size()) > echo + 1) echoes.pop_front();
    theirs = echoes.front();
    theirs.position[0] += 250;
    ShowPartner(c, layer, &theirs);
}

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
        std::fprintf(stderr, "coop: > %s\ncoop: %s\n", line.substr(0, 300).c_str(), result.c_str());
        if (out) std::fprintf(out, "> %s\n%s\n", line.c_str(), result.c_str());
        if (k_abandoned()) break;
    }
    if (out) {
        std::fclose(out);
        std::remove(out_path.c_str());
        std::rename((out_path + ".tmp").c_str(), out_path.c_str());
    }
}

void Frame(CPU* c) {
    static unsigned frames = 0;
    if (console && ++frames % 10 == 0) ConsoleTick(c);
    if (!linking && echo <= 0) return;
    static const bool timed = std::getenv("PWR_COOP_TIMES") != nullptr;   // (tests: what the partner costs the game's thread)
    const double from = Now();
    PartnerTick(c);
    if (!timed) return;
    static double total = 0, longest = 0, told = 0;
    static int count = 0;
    const double took = Now() - from;
    total += took; longest = std::max(longest, took); ++count;
    if (from - told < 2) return;
    std::fprintf(stderr, "coop: the partner takes %.3f ms a frame, longest %.3f\n", total / count * 1000, longest * 1000);
    told = from; total = longest = 0; count = 0;
}

}   // namespace

extern "C" void msr_coop_install(void) {
    console = std::getenv("PWR_COOP_CONSOLE");
    if (const char* frames = std::getenv("PWR_COOP_ECHO")) echo = std::atoi(frames);
    const char* host = std::getenv("PWR_COOP_HOST");
    const char* join = std::getenv("PWR_COOP_JOIN");
    if (host || join) linking = coop_net_open(host != nullptr, std::atoi(host ? host : join));
    if (!console && echo <= 0 && !linking) return;
    // every function and global it uses has a place in this release (release.h), and the spawner and the skeleton's update
    // begin as they should (a game mod's code may differ)
    for (const GameAddr& at : {FrameLimiter, LuaStateAt, LuaDoString, LuaGetField, LuaToLString, LuaSetTop, MakeName, DropName,
                               GamePointer, FindActor, FindFlags, ActorEnable, SpawnerAt, SpawnActor, SpawnFlags, LayerAdd,
                               SetPosition, SetAngles, ModelVtable, SkeletonUpdate}) {
        if (u32{at}) continue;
        std::fprintf(stderr, "coop: not this game's code, left out\n");
        return;
    }
    if (rd32(SpawnActor) != 0xE92D40F8u || rd32(SkeletonUpdate) != 0xE3A02000u) {
        std::fprintf(stderr, "coop: not this game's code, left out\n");
        return;
    }
    if (!rt_add_call_hook(FrameLimiter, Frame)) std::fprintf(stderr, "coop: no hook left\n");
}
