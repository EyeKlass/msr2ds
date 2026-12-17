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
// PWR_COOP_ECHO=<frames> (tests only): the partner repeats Samus that many frames later, beside her.
//
// PWR_COOP_CONSOLE=<file> (tests only): when the file is there, its lines run on the game's thread, the results go to the
// log and to <file>.out, and the file is removed:
//   lua <code>               its value, or the error
//   call <address> <args>    a function of the game: numbers (hex), f1.5 (a float, in s0..), "text" (a C string),
//                            $text (an interned string's pointer), &text (the address of one)
//   peek <address> [words]
#include <array>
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
constexpr GameAddr MakeName{0x1B2D94};       // (&out, text): the interned string

constexpr GameAddr GamePointer{0x76F314};    // the game object
constexpr u32 SamusHandle = 0xF0, GameLayer = 0x318;   // in it: the handle (object at +8) to Samus; the level's layer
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
constexpr u32 MaxBones = 40;   // (her suits have 28)
struct Pose {
    std::array<float, 3> position{};
    float yaw = 0;
    u32 bones = 0;
    std::array<std::array<float, 12>, MaxBones> bone{};
};

float Rf(u32 a) { const u32 w = rd32(a); float f; std::memcpy(&f, &w, 4); return f; }
void Wf(u32 a, float f) { u32 w; std::memcpy(&w, &f, 4); wr32(a, w); }

u32 SamusActor() {
    const u32 game = Valid(GamePointer) ? rd32(GamePointer) : 0;
    const u32 handle = Valid(game + SamusHandle) ? rd32(game + SamusHandle) : 0;
    return Valid(handle + 8) ? rd32(handle + 8) : 0;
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

// ---- the partner's actor ----
constexpr const char* PartnerName = "CoopPartner";
u32 partner = 0, partner_layer = 0;

bool PartnerThere(CPU* c) {
    // (a level loaded or a save state: the actor went with the old one; its name is asked for, not its address trusted)
    if (!partner) return false;
    return Lua(c, std::string("return Game.GetEntity('") + PartnerName + "') ~= nil") == "true";
}

bool MakePartner(CPU* c, u32 samus) {
    const u32 layer = Valid(samus + EntityLayer) ? rd32(samus + EntityLayer) : 0;
    const u32 spawner = rd32(SpawnerAt);
    if (!Valid(layer) || !Valid(spawner)) return false;
    u32 kind = 0;
    Name(c, "samus", &kind);
    partner = CallGame(c, SpawnActor, {{spawner, Name(c, PartnerName), kind, SpawnFlags}, {}});
    if (!Valid(partner)) { partner = 0; return false; }
    Lua(c, std::string("for _, n in ipairs({'INPUT','MOVEMENT','COLLISION','GRAB','FIRE','GUN','AIM','ABILITY','SPECIALENERGY',"
                       "'PHASEDISPLACEMENT','DAMAGE','LIFE','ADNSCANNERUSER','BABYHATCHLINGCREATION','SCRIPT','INVENTORY',"
                       "'ANIMATION'}) do if Game.HasEntityComponent('") + PartnerName +
               "', n) then Game.DisableEntityComponent('" + PartnerName + "', n) end end");
    CallGame(c, LayerAdd, {{layer, partner}, {}});
    partner_layer = layer;
    std::fprintf(stderr, "coop: the partner's actor is %08x\n", static_cast<unsigned>(partner));
    return true;
}

void ShowPose(CPU* c, const Pose& pose) {
    CallGame(c, SetPosition, {{partner, Put(pose.position.data(), 12), 0}, {}});
    const float angles[3] = {0, pose.yaw, 0};
    CallGame(c, SetAngles, {{partner, Put(angles, 12)}, {}});
    u32 count = 0, skeleton = 0;
    const u32 bones = Bones(partner, &count, &skeleton);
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

int echo = 0;
std::deque<Pose> echoes;

void PartnerTick(CPU* c) {
    const u32 samus = SamusActor();
    const u32 layer = Valid(samus + EntityLayer) ? rd32(samus + EntityLayer) : 0;
    if (!layer) { echoes.clear(); return; }   // no level
    Pose pose;
    if (ReadPose(samus, pose)) echoes.push_back(pose);
    if (static_cast<int>(echoes.size()) <= echo) return;
    while (static_cast<int>(echoes.size()) > echo + 1) echoes.pop_front();
    if (layer != partner_layer || !PartnerThere(c)) {
        if (!MakePartner(c, samus)) return;
    }
    Pose shown = echoes.front();
    shown.position[0] += 250;
    ShowPose(c, shown);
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
    if (echo > 0) PartnerTick(c);
}

}   // namespace

extern "C" void msr_coop_install(void) {
    console = std::getenv("PWR_COOP_CONSOLE");
    if (const char* frames = std::getenv("PWR_COOP_ECHO")) echo = std::atoi(frames);
    if (!console && echo <= 0) return;
    if (!rt_add_call_hook(FrameLimiter, Frame)) std::fprintf(stderr, "coop: no hook left\n");
}
