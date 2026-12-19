// What the shared enemies shoot (online co-op): fireballs, acid, a Metroid's mines. An enemy thinks in one of the two games
// only (coop_foes.cpp), so it shoots only there. That game tells the other of each shot once, as it is born: its kind, who
// shot it, where, and how it flies. The other one takes a shot of that kind out of its own pool and launches it as its own
// enemy's attack would, at the moment the partner's world shows there (PartnerClock). From then on it is a shot like any
// other: it flies, hits and ends by the game's own rules, so it hurts the player it meets.
//
// An enemy's shot is told by its attack part, which is of a class of its own (ShotAttackVtable); Samus's missiles and
// bombs have none, and her beams are no actors. Its kind is the pool's: pool#wallfirefireballprojectile@... What flies it
// is another part, told by its method that takes the one who shot it (two versions of it, for all 18 classes): the game's
// attacks put the shot in its place, write its direction and speed into that part and call this (0x3BD74C, 0x395B34,
// 0x437654).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include "coop_game.h"

namespace coop {
namespace {

constexpr GameAddr ActorDelete{0x18002C};       // (game, actor)
constexpr GameAddr ShotAttackVtable{0x6D1F14};
constexpr GameAddr TakesShooterA{0x36C874}, TakesShooterB{0x2E3354};   // (the flying part, the actor that shot it)
constexpr u32 TakesShooter = 0xF0;              // their place in its method table
constexpr u32 Shooter = 0x178;                  // in it: the one who shot it (a handle, the actor at +8)
// in it: the direction (three numbers), the speed, how long it lives, and how long it waits
constexpr std::array<u32, 6> Flight{0x30, 0x34, 0x38, 0x60, 0x208, 0x2C8};
// A Metroid's large mine hovers along a path of its maker's AI: the flying part is of a class of its own, with three numbers
// more (whether the path starts beside it, how high, how fast) and the path, which the game's attack copies (0x437928)
constexpr GameAddr MineVtable{0x6DE6E0}, TakePath{0x42E58C};
constexpr std::array<u32, 3> MineWords{0x34C, 0x350, 0x388};
constexpr u32 ActorAI = 0x16C, AIPath = 0x884;
constexpr u32 LayerActors = 0xF0, ActorName = 0x3C, ActorAngles = 0xA4;
constexpr std::size_t LongestKind = 48;

struct Shot {
    u32 at_ms = 0, shooter = 0;                 // the partner's clock; the enemy's name
    std::array<float, 3> position{}, angles{};
    std::array<float, Flight.size()> flight{};
    std::array<u32, MineWords.size()> mine{};
    std::string kind;
};
std::deque<Shot> coming;                        // the partner's, until their moment
std::unordered_set<u32> flying;                 // the shots in this level, looked at once
std::deque<std::pair<u32, std::string>> launched;   // the partner's that are here, oldest first: the actor, its kind
std::unordered_map<u32, std::string> kinds;     // by an actor's name (its pointer): "" for what is no shot
std::string here;
bool trace = false;

u32 PartOf(u32 actor, u32 vtable) {
    const u32 list = rd32(actor + ActorParts), count = rd32(actor + ActorPartCount);
    for (u32 i = 0; i < count && count <= 40 && ValidRange(list, count * 4); ++i) {
        const u32 part = rd32(list + i * 4);
        if (ValidRange(part, 0x20) && rd32(part) == vtable) return part;
    }
    return 0;
}
u32 FlyingPart(u32 actor) {
    const u32 list = rd32(actor + ActorParts), count = rd32(actor + ActorPartCount);
    for (u32 i = 0; i < count && count <= 40 && ValidRange(list, count * 4); ++i) {
        const u32 part = rd32(list + i * 4), table = ValidRange(part, 0x2D0) ? rd32(part) : 0;
        if (!ValidRange(table, TakesShooter + 4)) continue;
        const u32 method = rd32(table + TakesShooter);
        if (method == TakesShooterA || method == TakesShooterB) return part;
    }
    return 0;
}

// "wallfirefireballprojectile" of pool#wallfirefireballprojectile@wallfirefireballprojectile3, when it is an enemy's shot
const std::string& KindOf(u32 actor) {
    const u32 name = rd32(actor + ActorName);
    if (const auto it = kinds.find(name); it != kinds.end()) return it->second;
    if (kinds.size() > 4000) kinds.clear();
    const u32 at = Valid(name) ? rd32(name) : 0;
    const std::string text = Valid(at) ? Text(at, 80) : "";
    const std::size_t end = text.find('@');
    const bool shot = text.rfind("pool#", 0) == 0 && end != std::string::npos && end - 5 <= LongestKind && PartOf(actor, ShotAttackVtable);
    return kinds[name] = shot ? text.substr(5, end - 5) : "";
}

void PutWord(std::string& out, const void* word) { out.append(static_cast<const char*>(word), 4); }

// The shots born since the last frame: those of an enemy this game drives for both go to the partner
void Look(u32 layer, bool with_partner) {
    static std::unordered_set<u32> now;
    now.clear();
    u32 node = rd32(layer + LayerActors);
    for (int i = 0; node && i < 2000 && ValidRange(node, 8); ++i, node = rd32(node + 4)) {
        const u32 actor = rd32(node);
        if (!ValidRange(actor, 0x1D0)) continue;
        const std::string& kind = KindOf(actor);
        if (kind.empty()) continue;
        now.insert(actor);
        if (flying.count(actor) || !with_partner) continue;
        const u32 part = FlyingPart(actor), handle = part ? rd32(part + Shooter) : 0;
        const u32 by = ValidRange(handle, 12) ? rd32(handle + 8) : 0;
        Shot shot;
        shot.shooter = by ? FoeDriven(by) : 0;
        if (trace) std::fprintf(stderr, "coop: a shot, %s by %08x%s\n", kind.c_str(), static_cast<unsigned>(by), shot.shooter ? ": the partner is told" : "");
        if (!shot.shooter) continue;
        shot.at_ms = static_cast<u32>(static_cast<unsigned long long>(Now() * 1000));
        const u32 m = actor + EntityMatrix;
        bool good = true;
        for (u32 k = 0; k < 3; ++k) {
            shot.position[k] = Rf(m + 12 + k * 16);
            shot.angles[k] = Rf(actor + ActorAngles + k * 4);
            good = good && std::isfinite(shot.position[k]) && std::isfinite(shot.angles[k]);
        }
        for (std::size_t k = 0; k < Flight.size(); ++k) { shot.flight[k] = Rf(part + Flight[k]); good = good && std::isfinite(shot.flight[k]); }
        if (!good) continue;
        if (rd32(part) == MineVtable && ValidRange(part, 0x390)) for (std::size_t k = 0; k < MineWords.size(); ++k) shot.mine[k] = rd32(part + MineWords[k]);
        std::string message(1, static_cast<char>(BoltMessage));
        const u32 area = NameHash(here);
        PutWord(message, &area); PutWord(message, &shot.at_ms); PutWord(message, &shot.shooter);
        for (const float& v : shot.position) PutWord(message, &v);
        for (const float& v : shot.angles) PutWord(message, &v);
        for (const float& v : shot.flight) PutWord(message, &v);
        for (const u32& v : shot.mine) PutWord(message, &v);
        coop_net_say(message + kind);
    }
    flying.swap(now);
}

Shot waiting;                                   // for a place in its pool (its kind: empty for none)

void Launch(CPU* c, u32 layer, const Shot& shot) {
    const u32 spawner = rd32(SpawnerAt);
    if (!Valid(spawner)) return;
    const auto take = [&] {
        u32 slot = 0;
        Name(c, shot.kind, &slot);
        const u32 taken = CallGame(c, SpawnActor, {{spawner, Name(c, "CoopBolt"), slot, SpawnFlags}, {}});
        CallGame(c, DropName, {{slot}, {}});
        return ValidRange(taken, 0x1D0) ? taken : 0;
    };
    u32 actor = take();
    if (!actor) {   // its pool is used up (a Metroid has one large mine): the oldest of the partner's that is still here goes
        std::erase_if(launched, [](const auto& one) { return !flying.count(one.first); });
        const auto old = std::find_if(launched.begin(), launched.end(), [&](const auto& one) { return one.second == shot.kind; });
        if (old == launched.end()) return;      // (or this area has none)
        CallGame(c, ActorDelete, {{rd32(GamePointer), old->first}, {}});
        flying.erase(old->first);
        launched.erase(old);
        waiting = shot;                         // (it is back in the pool at the end of the frame)
        return;
    }
    const u32 part = FlyingPart(actor);
    if (!part || !PartOf(actor, ShotAttackVtable)) {   // (not what its name says)
        CallGame(c, ActorDelete, {{rd32(GamePointer), actor}, {}});
        return;
    }
    const u32 by = FoeActor(shot.shooter);
    CallGame(c, SetPosition, {{actor, Put(shot.position.data(), 12), 0}, {}});
    CallGame(c, SetAngles, {{actor, Put(shot.angles.data(), 12)}, {}});
    for (std::size_t k = 0; k < 3; ++k) Wf(part + Flight[k], shot.flight[k]);
    CallGame(c, rd32(rd32(part) + TakesShooter), {{part, by}, {}});
    for (std::size_t k = 3; k < Flight.size(); ++k) Wf(part + Flight[k], shot.flight[k]);
    if (rd32(part) == MineVtable && ValidRange(part, 0x390)) {
        for (std::size_t k = 0; k < MineWords.size(); ++k) wr32(part + MineWords[k], shot.mine[k]);
        const u32 ai = ValidRange(by, ActorAI + 4) ? rd32(by + ActorAI) : 0;
        if (ValidRange(ai, AIPath + 0x20) && KindOfFoe(by) == FoeKind::Metroid) CallGame(c, TakePath, {{part, ai + AIPath}, {}});
    }
    CallGame(c, LayerAdd, {{layer, actor}, {}});
    flying.insert(actor);
    launched.emplace_back(actor, shot.kind);
    if (launched.size() > 64) launched.pop_front();
    if (trace) std::fprintf(stderr, "coop: the partner's shot, %s by %08x, is %08x here\n", shot.kind.c_str(), static_cast<unsigned>(by), static_cast<unsigned>(actor));
}

}   // namespace

void BoltsReset() { coming.clear(); flying.clear(); kinds.clear(); launched.clear(); waiting = {}; trace = std::getenv("PWR_COOP_TRACE") != nullptr; }

void BoltsMessage(const std::string& message, const std::string& area) {   // checked before any of it is used: it comes from another computer
    constexpr std::size_t Head = 1 + 4 * (3 + 6 + Flight.size() + MineWords.size());
    if (message.size() <= Head || message.size() > Head + LongestKind || coming.size() >= 64) return;
    std::size_t at = 1;
    const auto take = [&](void* out) { std::memcpy(out, message.data() + at, 4); at += 4; };
    u32 where = 0;
    Shot shot;
    take(&where); take(&shot.at_ms); take(&shot.shooter);
    if (where != NameHash(area)) return;
    bool good = true;
    for (float& v : shot.position) { take(&v); good = good && std::fabs(v) < 1e6f; }
    for (float& v : shot.angles) { take(&v); good = good && std::fabs(v) < 1000.f; }
    for (float& v : shot.flight) { take(&v); good = good && std::fabs(v) < 1e5f; }
    for (u32& v : shot.mine) take(&v);
    for (int k = 1; k < 3; ++k) { float v; std::memcpy(&v, &shot.mine[k], 4); good = good && std::fabs(v) < 1e6f; }
    shot.mine[0] &= 1;
    shot.kind = message.substr(at);
    good = good && std::all_of(shot.kind.begin(), shot.kind.end(), [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_'; });
    if (good) coming.push_back(shot);
}

void BoltsTick(CPU* c, u32 layer, const std::string& area, bool with_partner) {
    if (area != here) { here = area; BoltsReset(); }
    if (!layer || area.empty()) return;
    Look(layer, with_partner);
    if (!with_partner) { coming.clear(); waiting = {}; return; }
    if (!waiting.kind.empty()) {
        const Shot shot = std::exchange(waiting, {});
        Launch(c, layer, shot);
        if (k_abandoned()) return;
    }
    const double clock = PartnerClock();
    while (!coming.empty() && static_cast<s32>(static_cast<u32>(static_cast<long long>(clock * 1000)) - coming.front().at_ms) >= 0) {
        const Shot shot = coming.front();
        coming.pop_front();
        Launch(c, layer, shot);
        if (k_abandoned()) return;
    }
}

}   // namespace coop
