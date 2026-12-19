// One world's enemies (online co-op): both players see the same enemy in the same place, doing the same; it hurts either
// of them, and either can kill it.
//
// Each game has its own copy of an enemy, under the same spawn point's name. One of the two games drives it: there it
// thinks and moves as the game has it. That game sends where it is and its pose 30 times a second, and in the other one
// the copy's brain is off (its AI, navigation, movement, animation and script parts) and it is put where the first one
// has it, as late as the partner's Samus is (PartnerClock), so she and it fit together. Everything else of the copy is on:
// touching it hurts, shots hit it, and what it loses goes to the other game (coop_fight.cpp).
//
// The game of the nearer player drives, so an enemy goes for the one it can reach: its attacks, and the answer to them,
// happen in the game of the one attacked. A game takes an enemy over when its player is clearly nearer, or when the other
// game is paused or has not said anything about it for a while. Each take-over counts the enemy's `turn` up; of two that
// both think they drive it, the higher turn does, and of the same turn the host's.
//
// Metroids are shared the same way once their fight runs in both games: each plays the fight's opening itself. The other
// bosses' fights are scripts in stages, and stay each game's own (their life is shared).
//
// The dead. A killed enemy stays dead until its area is loaded again. In a world for two it is dead for both: each game
// tells a partner who comes into its area whom it has seen die there; a copy that is there is taken away, and one that
// would come is not made (FoeMayCome, the spawn points' hook).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <set>
#include <unordered_map>
#include "coop_game.h"

namespace coop {
namespace {

constexpr GameAddr ActorDelete{0x18002C};    // (game, actor): gone at the end of the frame
constexpr GameAddr SpawnPointVtable{0x6D538C}, AttackVtable{0x6D110C}, CollisionVtable{0x6D3360};
constexpr u32 LayerActors = 0xF0;            // the first of the level's actors: (actor, next)
constexpr u32 ActorName = 0x3C, ActorShown = 0x1C4, ActorAngles = 0xA4;
constexpr u32 PartOn = 0x18, PartTime = 0x1C;   // of a part: on; the time of its last update
constexpr std::array<const char*, 5> Brain{"AI", "AINAVIGATION", "MOVEMENT", "ANIMATION", "SCRIPT"};

constexpr u32 MaxBones = CoopFoeBones;
constexpr double SendEvery = 1 / 30., Quiet = .5, Settle = 1.;
constexpr double Opening = 5.;               // a Metroid's fight runs so many seconds before it is shared
constexpr float Reach = 3000.f;              // farther from the partner than this, an enemy is not sent
constexpr float Jump = 500.f;                // a move this far between two states is not smoothed

struct Bone { std::array<float, 4> turn; std::array<float, 3> offset; };
struct Look {                                // an enemy as it shows
    u8 flags = 0;
    std::array<float, 3> position{}, angles{};
    u32 bones = 0;
    std::array<Bone, MaxBones> bone{};
};
struct State { double at; Look look; };

struct Foe {
    std::string name;
    u32 actor = 0;
    bool mine = true;                        // this game drives it
    u16 turn = 0;
    double changed = 0, heard = 0;           // who drives it, since; the partner's last word about it
    double since = 0;                        // this actor is there since
    bool ready = false;                      // it may be shared
    bool held = false;                       // its brain is off
    std::array<u32, Brain.size()> brain{};   // the parts switched off, to be switched on again
    u32 attack = 0, collision = 0;
    u32 skeleton = 0;
    u8 animator = 0;                         // its skeleton's SkeletonHeld as the game has it: it also says whose the
                                             // animator is, so anything else there frees it twice as the level goes (2026-12-18)
    std::deque<State> states;
    std::array<float, 3> slack{};            // where it was shown less where it should be, as it changed hands
    double slack_at = 0;
};

std::unordered_map<u32, Foe> foes;           // by the hash of their spawn point's name
std::set<u32> gone;                          // dead in this area, here or in the partner's game
bool host = false, trace = false, together = false, scanned = false;
double next_send = 0, next_scan = 0;
std::string here;

std::array<float, 4> Quaternion(const float m[12]) {   // of a turn's matrix, rows of 4
    const float r00 = m[0], r11 = m[5], r22 = m[10], sum = r00 + r11 + r22;
    if (sum > 0) {
        const float s = std::sqrt(sum + 1) * 2;
        return {(m[9] - m[6]) / s, (m[2] - m[8]) / s, (m[4] - m[1]) / s, s / 4};
    }
    if (r00 > r11 && r00 > r22) {
        const float s = std::sqrt(1 + r00 - r11 - r22) * 2;
        return {s / 4, (m[1] + m[4]) / s, (m[2] + m[8]) / s, (m[9] - m[6]) / s};
    }
    if (r11 > r22) {
        const float s = std::sqrt(1 + r11 - r00 - r22) * 2;
        return {(m[1] + m[4]) / s, s / 4, (m[6] + m[9]) / s, (m[2] - m[8]) / s};
    }
    const float s = std::sqrt(1 + r22 - r00 - r11) * 2;
    return {(m[2] + m[8]) / s, (m[6] + m[9]) / s, s / 4, (m[4] - m[1]) / s};
}
void Matrix(const Bone& b, float m[12]) {
    auto [x, y, z, w] = b.turn;
    const float n = std::sqrt(x * x + y * y + z * z + w * w);
    if (n > 1e-6f) { x /= n; y /= n; z /= n; w /= n; } else { x = y = z = 0; w = 1; }
    const float out[12] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w), b.offset[0],
                           2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w), b.offset[1],
                           2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y), b.offset[2]};
    std::copy(out, out + 12, m);
}

// ---- an enemy here ----
bool IsOn(u32 part) { return part && rd8(part + PartOn) != 0; }
void Switch(CPU* c, u32 part, bool on) { if (part && IsOn(part) != on) CallGame(c, PartEnable, {{part, on}, {}}); }

void Learn(Foe& foe, u32 actor) {   // the actor its spawn point has now
    foe.actor = actor;
    foe.since = Now();
    foe.held = false;
    foe.states.clear();
    foe.attack = foe.collision = 0;
    foe.slack_at = 0;
    const u32 list = actor ? rd32(actor + ActorParts) : 0, count = actor ? rd32(actor + ActorPartCount) : 0;
    for (u32 i = 0; i < count && count <= 64 && ValidRange(list, count * 4); ++i) {
        const u32 part = rd32(list + i * 4), kind = ValidRange(part, 0x20) ? rd32(part) : 0;
        if (kind == AttackVtable) foe.attack = part;
        if (kind == CollisionVtable) foe.collision = part;
    }
}

void Hold(CPU* c, Foe& foe) {
    if (foe.held || !foe.actor) return;
    foe.held = true;
    u32 count = 0;
    foe.skeleton = 0;
    if (ModelBones(foe.actor, MaxBones, &count, &foe.skeleton)) foe.animator = rd8(foe.skeleton + SkeletonHeld);
    for (std::size_t i = 0; i < Brain.size(); ++i) {
        u32 slot = 0;
        Name(c, Brain[i], &slot);
        const u32 part = CallGame(c, ActorPart, {{foe.actor, slot}, {}});
        CallGame(c, DropName, {{slot}, {}});
        foe.brain[i] = IsOn(part) ? part : 0;
        Switch(c, foe.brain[i], false);
    }
}
void LetGo(CPU* c, Foe& foe) {
    if (!foe.held || !foe.actor) return;
    foe.held = false;
    u32 count = 0, skeleton = 0;
    if (ModelBones(foe.actor, MaxBones, &count, &skeleton) && skeleton == foe.skeleton) wr8(skeleton + SkeletonHeld, foe.animator);
    for (std::size_t i = Brain.size(); i-- > 0;) Switch(c, foe.brain[i], true);
    Switch(c, foe.attack, true);
    Switch(c, foe.collision, true);
}

enum LookFlags : u8 { Shown = 1, Attacks = 2, Solid = 4 };
bool ReadLook(const Foe& foe, Look& look) {
    const u32 bones = ModelBones(foe.actor, MaxBones, &look.bones);
    if (!bones) return false;
    const u32 m = foe.actor + EntityMatrix;
    look.position = {Rf(m + 12), Rf(m + 28), Rf(m + 44)};
    for (u32 i = 0; i < 3; ++i) look.angles[i] = Rf(foe.actor + ActorAngles + i * 4);
    look.flags = static_cast<u8>((rd8(foe.actor + ActorShown) ? Shown : 0) | (IsOn(foe.attack) ? Attacks : 0) | (IsOn(foe.collision) ? Solid : 0));
    for (u32 i = 0; i < look.bones; ++i) {
        float rows[12];
        for (u32 k = 0; k < 12; ++k) rows[k] = Rf(bones + i * BoneStride + k * 4);
        look.bone[i] = {Quaternion(rows), {rows[3], rows[7], rows[11]}};
        for (const float v : look.bone[i].turn) if (!std::isfinite(v)) return false;
    }
    return std::isfinite(look.position[0]) && std::isfinite(look.position[1]) && std::isfinite(look.position[2]);
}
void Place(CPU* c, Foe& foe, const Look& look) {
    std::array<float, 3> at = look.position;
    if (foe.slack_at > 0) {   // it changed hands: from where it was to where it is, in a quarter of a second
        const float left = 1.f - static_cast<float>((Now() - foe.slack_at) / .25);
        if (left <= 0) foe.slack_at = 0;
        else for (int i = 0; i < 3; ++i) at[i] += foe.slack[i] * left;
    }
    CallGame(c, SetPosition, {{foe.actor, Put(at.data(), 12), 0}, {}});
    CallGame(c, SetAngles, {{foe.actor, Put(look.angles.data(), 12)}, {}});
    Switch(c, foe.attack, look.flags & Attacks);
    Switch(c, foe.collision, look.flags & Solid);
    u32 count = 0, skeleton = 0;
    const u32 bones = ModelBones(foe.actor, MaxBones, &count, &skeleton);
    if (!bones || count != look.bones) return;
    for (u32 i = 0; i < count; ++i) {
        float rows[12];
        Matrix(look.bone[i], rows);
        for (u32 k = 0; k < 12; ++k) Wf(bones + i * BoneStride + k * 4, rows[k]);
    }
    PoseTaken(c, skeleton);
}
Look Between(const Look& a, const Look& b, float t) {
    const float dx = b.position[0] - a.position[0], dy = b.position[1] - a.position[1];
    if (a.bones != b.bones || dx * dx + dy * dy > Jump * Jump) return t < 1 ? a : b;
    Look look = a;
    const auto mix = [t](float x, float y) { return x + (y - x) * t; };
    for (int i = 0; i < 3; ++i) {
        look.position[i] = mix(a.position[i], b.position[i]);
        look.angles[i] = a.angles[i] + std::remainder(b.angles[i] - a.angles[i], 2 * 3.14159265f) * t;
    }
    for (u32 i = 0; i < a.bones; ++i) {
        const Bone &p = a.bone[i], &q = b.bone[i];
        float dot = 0;
        for (int k = 0; k < 4; ++k) dot += p.turn[k] * q.turn[k];
        for (int k = 0; k < 4; ++k) look.bone[i].turn[k] = mix(p.turn[k], dot < 0 ? -q.turn[k] : q.turn[k]);
        for (int k = 0; k < 3; ++k) look.bone[i].offset[k] = mix(p.offset[k], q.offset[k]);
    }
    return look;
}

// ---- over the link ----
s16 Pack(float v, float unit) { return static_cast<s16>(std::clamp(std::round(v * unit), -32767.f, 32767.f)); }
constexpr float TurnUnit = 32767.f, OffsetUnit = 32.f;

void Flush(std::string& body, u32 count) {
    if (!count) return;
    CoopFoes head{};
    CoopStamp(head.header, CoopFoesKind, sizeof head + body.size());
    head.area = NameHash(here);
    head.count = static_cast<u8>(count);
    std::string datagram(reinterpret_cast<const char*>(&head), sizeof head);
    datagram += body;
    coop_net_send(datagram.data(), static_cast<int>(datagram.size()));
    body.clear();
}

void Send(const std::vector<u32>& these) {
    std::string body;
    u32 count = 0;
    for (const u32 hash : these) {
        const Foe& foe = foes[hash];
        Look look;
        if (!ReadLook(foe, look)) continue;
        CoopFoe one{};
        one.name = hash;
        one.turn = foe.turn;
        one.flags = look.flags;
        one.bones = static_cast<u8>(look.bones);
        for (int i = 0; i < 3; ++i) { one.position[i] = look.position[i]; one.angles[i] = look.angles[i]; }
        std::string text(reinterpret_cast<const char*>(&one), sizeof one);
        for (u32 i = 0; i < look.bones; ++i) {
            s16 packed[7];
            for (int k = 0; k < 4; ++k) packed[k] = Pack(look.bone[i].turn[k], TurnUnit);
            for (int k = 0; k < 3; ++k) packed[4 + k] = Pack(look.bone[i].offset[k], OffsetUnit);
            text.append(reinterpret_cast<const char*>(packed), sizeof packed);
        }
        if (sizeof(CoopFoes) + body.size() + text.size() > static_cast<std::size_t>(CoopMaxDatagram)) { Flush(body, count); count = 0; }
        body += text;
        ++count;
    }
    Flush(body, count);
}

void SayGone() {   // whom this game has seen die in this area
    if (gone.empty()) return;
    std::string message(1, static_cast<char>(GoneMessage));
    const auto put = [&](u32 v) { message.append(reinterpret_cast<const char*>(&v), 4); };
    put(NameHash(here));
    for (const u32 hash : gone) put(hash);
    coop_net_say(message);
    std::fprintf(stderr, "coop: the partner is told of %u dead enemies here\n", static_cast<unsigned>(gone.size()));
}

// The spawn points that were there before the hook could see them make anything (a save state, a level's start)
void Scan(u32 layer) {
    u32 node = rd32(layer + LayerActors);
    for (int i = 0; node && i < 2000 && ValidRange(node, 8); ++i, node = rd32(node + 4)) {
        const u32 actor = rd32(node);
        if (!ValidRange(actor, 0x60)) continue;
        const u32 list = rd32(actor + ActorParts), count = rd32(actor + ActorPartCount);
        if (count > 8 || !ValidRange(list, count * 4)) continue;   // (a spawn point has three parts)
        for (u32 k = 0; k < count; ++k) {
            const u32 part = rd32(list + k * 4);
            if (!ValidRange(part, 0xA0) || rd32(part) != SpawnPointVtable) continue;
            const u32 name = rd32(actor + ActorName), text = Valid(name) ? rd32(name) : 0;
            if (!Valid(text)) continue;
            Enemy& enemy = Enemies()[Text(text, 100)];
            if (!enemy.point) enemy.point = part;
        }
    }
}

float Apart(u32 actor, const std::array<float, 3>& from) {
    const u32 m = actor + EntityMatrix;
    return std::hypot(Rf(m + 12) - from[0], Rf(m + 28) - from[1]);
}

// The game stands still (a menu, a message): its parts are not updated
bool StandsStill(u32 player) {
    static u32 last = 0;
    static double moved = 0;
    const u32 model = ValidRange(player, EntityModel + 4) ? rd32(player + EntityModel) : 0;
    const u32 time = ValidRange(model, 0x20) ? rd32(model + PartTime) : 0;
    if (time != last) { last = time; moved = Now(); }
    return Now() - moved > .25;
}

}   // namespace

// By its pool's name: pool#gullugg@gullugg0, pool#alphaevolved@alphaevolved0 ...
FoeKind KindOfFoe(u32 actor) {
    static std::unordered_map<u32, FoeKind> kinds;
    const u32 name = rd32(actor + ActorName);
    if (const auto it = kinds.find(name); it != kinds.end()) return it->second;
    if (kinds.size() > 2000) kinds.clear();
    const u32 at = Valid(name) ? rd32(name) : 0;
    const std::string text = Valid(at) ? Text(at, 40) : "";
    const auto is = [&](std::initializer_list<const char*> list) {
        return std::any_of(list.begin(), list.end(), [&](const char* kind) { return text.rfind(std::string("pool#") + kind, 0) == 0; });
    };
    return kinds[name] = is({"arachnus", "manicminerbot", "queen", "ridley"}) ? FoeKind::Scripted
                       : is({"alpha", "gamma", "zeta", "omega", "metroid"}) ? FoeKind::Metroid : FoeKind::Common;
}

u32 FoeDriven(u32 actor) {
    for (const auto& [hash, foe] : foes)
        if (foe.actor == actor) return together && foe.ready && foe.mine ? hash : 0;
    return 0;
}
u32 FoeActor(u32 name) {
    const auto it = foes.find(name);
    return it != foes.end() ? it->second.actor : 0;
}

void FoesStart(bool hosting) { host = hosting; trace = std::getenv("PWR_COOP_TRACE") != nullptr; FoesReset(); }
void FoesReset() { foes.clear(); gone.clear(); scanned = false; next_scan = 0; }

bool FoeMayCome(const std::string& name) { return !coop_net_linked() || !gone.count(NameHash(name)); }
void FoeDied(CPU* c, const std::string& name, bool ordinary) {   // here or there: its own death plays with its parts on
    const u32 hash = NameHash(name);
    if (ordinary) gone.insert(hash);
    if (const auto it = foes.find(hash); it != foes.end()) { LetGo(c, it->second); it->second.mine = true; }
}

void FoesGone(CPU* c, const std::string& message, const std::string& area) {
    u32 v = 0;
    if (message.size() < 5 || message.size() % 4 != 1) return;
    std::memcpy(&v, message.data() + 1, 4);
    if (v != NameHash(area)) return;
    u32 taken = 0;
    for (std::size_t at = 5; at + 4 <= message.size(); at += 4) { std::memcpy(&v, message.data() + at, 4); gone.insert(v); }
    for (auto& [name, enemy] : Enemies()) {
        if (!gone.count(NameHash(name))) continue;
        const u32 life = LifeOf(enemy);
        if (!life || !OrdinaryLife(life) || !(Rf(life + LifeLeft) > 0)) continue;
        CallGame(c, ActorDelete, {{rd32(GamePointer), enemy.actor}, {}});
        enemy.known = false;
        foes.erase(NameHash(name));
        ++taken;
    }
    std::fprintf(stderr, "coop: dead in the partner's game: %u enemies, %u of them taken away here\n",
                 static_cast<unsigned>((message.size() - 5) / 4), static_cast<unsigned>(taken));
}

// A datagram about the partner's enemies: checked before any of it is used, it comes from another computer
void FoesReceive(const u8* data, int size) {
    CoopFoes head;
    if (size < static_cast<int>(sizeof head)) return;
    std::memcpy(&head, data, sizeof head);
    if (head.header.size != size || head.area != NameHash(here)) return;
    int at = sizeof head;
    const double when = head.header.time_ms / 1000.0;
    for (int n = 0; n < head.count; ++n) {
        CoopFoe one;
        if (size - at < static_cast<int>(sizeof one)) return;
        std::memcpy(&one, data + at, sizeof one);
        at += sizeof one;
        if (one.bones > MaxBones || size - at < one.bones * 14) return;
        State state{when, {}};
        Look& look = state.look;
        look.flags = one.flags;
        look.bones = one.bones;
        bool good = true;
        for (int i = 0; i < 3; ++i) {
            look.position[i] = one.position[i];
            look.angles[i] = one.angles[i];
            good = good && std::fabs(look.position[i]) < 1e6f && std::fabs(look.angles[i]) < 100.f;
        }
        for (int i = 0; i < one.bones; ++i, at += 14) {
            s16 packed[7];
            std::memcpy(packed, data + at, 14);
            for (int k = 0; k < 4; ++k) look.bone[i].turn[k] = packed[k] / TurnUnit;
            for (int k = 0; k < 3; ++k) look.bone[i].offset[k] = packed[4 + k] / OffsetUnit;
        }
        const auto it = foes.find(one.name);
        if (!good || it == foes.end() || !it->second.ready) continue;
        Foe& foe = it->second;
        const s16 ahead = static_cast<s16>(one.turn - foe.turn);
        if (ahead < 0 || (foe.mine && ahead == 0 && host)) continue;
        if (foe.mine) {
            foe.mine = false;
            foe.changed = Now();
            foe.states.clear();
            if (trace) std::fprintf(stderr, "coop: the partner's game drives %s (turn %d)\n", foe.name.c_str(), one.turn);
        }
        foe.turn = one.turn;
        foe.heard = Now();
        if (!foe.states.empty() && foe.states.back().at >= when) continue;   // late
        foe.states.push_back(std::move(state));
        while (foe.states.size() > 30) foe.states.pop_front();
    }
}

void FoesTick(CPU* c, u32 layer, const std::string& area, bool with_partner) {
    if (area != here) { here = area; FoesReset(); }
    const double now = Now();
    const bool was = together;
    together = with_partner;
    if (together && !was) SayGone();
    if (!layer || area.empty()) return;
    if (!scanned || now >= next_scan) { Scan(layer); scanned = true; next_scan = now + 5; }
    if (!together) {
        if (was) for (auto& [hash, foe] : foes) { LetGo(c, foe); foe.mine = true; }
        return;
    }
    const u32 player = Held(PlayerHandle);
    std::array<float, 3> them{};
    if (!ValidRange(player, 0x1D0) || !PartnerAt(them)) return;
    const u32 m = player + EntityMatrix;
    const std::array<float, 3> me{Rf(m + 12), Rf(m + 28), Rf(m + 44)};
    const bool still = StandsStill(player);
    const double clock = PartnerClock();
    std::vector<u32> sending;
    for (auto& [name, enemy] : Enemies()) {
        const u32 life = LifeOf(enemy);
        const u32 hash = NameHash(name);
        if (!life || !(Rf(life + LifeLeft) > 0)) {
            if (!life) foes.erase(hash);   // (gone from this level)
            continue;
        }
        const auto known = foes.find(hash);
        // (nor one that is there only for its entrance: Alpha_005_Intro)
        if (known == foes.end() && (KindOfFoe(enemy.actor) == FoeKind::Scripted || name.find("Intro") != std::string::npos)) continue;
        Foe& foe = known == foes.end() ? foes[hash] : known->second;
        if (foe.actor != enemy.actor) { foe.name = name; foe.mine = true; Learn(foe, enemy.actor); }
        foe.ready = OrdinaryLife(life) || now - foe.since > Opening;
        if (!foe.ready) continue;
        const float mine = Apart(foe.actor, me), theirs = Apart(foe.actor, them);
        if (!foe.mine && !still) {
            const bool quiet = now - foe.heard > Quiet, nearer = now - foe.changed > Settle && mine + 200.f < theirs * .8f;
            if (quiet || nearer) {
                foe.mine = true;
                foe.changed = now;
                ++foe.turn;
                foe.states.clear();
                LetGo(c, foe);
                if (trace) std::fprintf(stderr, "coop: this game drives %s (turn %d, %s)\n", name.c_str(), foe.turn, quiet ? "the partner's is quiet" : "nearer");
            }
        }
        if (foe.mine) {
            if (!still && theirs < Reach) sending.push_back(hash);
            continue;
        }
        // the partner's: as it was there at the moment her pose is from
        while (foe.states.size() > 1 && foe.states[1].at <= clock) foe.states.pop_front();
        if (foe.states.empty() || (foe.states.front().at > clock && !foe.held)) continue;
        const State& a = foe.states.front();
        Look look = a.look;
        if (foe.states.size() > 1 && clock > a.at) look = Between(a.look, foe.states[1].look, static_cast<float>((clock - a.at) / (foe.states[1].at - a.at)));
        if (!foe.held) {
            Hold(c, foe);
            const u32 at = foe.actor + EntityMatrix;
            foe.slack = {Rf(at + 12) - look.position[0], Rf(at + 28) - look.position[1], Rf(at + 44) - look.position[2]};
            foe.slack_at = std::hypot(foe.slack[0], foe.slack[1]) < Jump * 2 ? now : 0;
        }
        Place(c, foe, look);
        if (k_abandoned()) return;
    }
    if (now >= next_send) {
        const double every = coop_net_local() ? SendEvery / 2 : SendEvery;   // (on one computer the enemies show sooner: Late in coop_partner.cpp)
        next_send = std::max(next_send + every, now - every);
        Send(sending);
    }
}

// (tests) who drives which enemy: name, 1 this game, its turn, held, where it is, states waiting
std::string FoeText() {
    std::string out;
    for (auto& [hash, foe] : foes) {
        char line[96];
        const u32 at = foe.actor + EntityMatrix;
        std::snprintf(line, sizeof line, "\t%d\t%d\t%d\t%.1f\t%.1f\t%u;", foe.mine, foe.turn, foe.held, Rf(at + 12), Rf(at + 28), static_cast<unsigned>(foe.states.size()));
        out += foe.name + line;
    }
    return out;
}

// (tests) everything in the level: its name, its actor, where it is, its parts' method tables
std::string ActorText() {
    std::string out;
    const u32 layer = LevelLayer();
    u32 node = layer ? rd32(layer + LayerActors) : 0;
    for (int i = 0; node && i < 2000 && ValidRange(node, 8); ++i, node = rd32(node + 4)) {
        const u32 actor = rd32(node);
        if (!ValidRange(actor, 0x60)) continue;
        const u32 name = rd32(actor + ActorName), text = Valid(name) ? rd32(name) : 0, at = actor + EntityMatrix;
        char line[96];
        std::snprintf(line, sizeof line, "\t%08x\t%.0f\t%.0f\t", static_cast<unsigned>(actor), Rf(at + 12), Rf(at + 28));
        out += (Valid(text) ? Text(text, 60) : std::string("-")) + line;
        const u32 list = rd32(actor + ActorParts), count = rd32(actor + ActorPartCount);
        for (u32 k = 0; k < count && count <= 40 && ValidRange(list, count * 4); ++k) {
            std::snprintf(line, sizeof line, "%x ", static_cast<unsigned>(rd32(rd32(list + k * 4))));
            out += line;
        }
        out += ';';
    }
    return out;
}

}   // namespace coop
