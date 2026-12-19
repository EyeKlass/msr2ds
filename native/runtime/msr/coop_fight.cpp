// Fighting together (online co-op): the partner's shots, and enemies whose life both players take.
//
// Shots. Samus's guns are objects of her gun component, and of the Morph Ball's: each beam, the missiles, the bombs. A
// shot is a call of the gun's fire method (table +0x18) with a small structure; where it starts the gun reads from its
// owner's cannon, and where it goes from the owner's aim (AimDirection). The partner's actor has the same guns, so each
// shot of this player's is called again on them in the partner's game, when her pose of that moment shows
// (PartnerClock), with the direction it had here: her actor has no aim of its own. What such a shot hits loses nothing by it (EnemyHit): the
// damage comes from the game of the one who shot. Doors and blocks do open, in both games.
//
// Enemies. Each game moves its own; a spawn point has the same name in both, so an enemy is named by the point it came
// from (SpawnHook). What an enemy's life drops by here is taken from it there as well (Hit), and the last of it kills it
// the way the game does, so a Metroid's fight ends for both (its doors, its DNA). A hit also says what the enemy has left
// in the game of the one who hit it: one that is dead there dies here, whatever its life here, so a sum that rounds a
// little differently in each game never leaves it alive with a sliver; one whose last life went only here is told back.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <map>
#include "coop_game.h"
#include "coop_net.h"

namespace coop {
namespace {

constexpr GameAddr SpawnPointSpawn{0x204514};   // (spawn point component): the actor it makes
constexpr GameAddr EnemyDamage{0x3648F8};       // (life component, hit): cheats.cpp
constexpr u32 HitDamage = 0x04, HitBy = 0x08;   // in a hit: the damage, the actor whose it is
constexpr u32 ComponentActor = 0x08, SpawnPointActor = 0x98, ActorName = 0x3C, ActorLife = 0x12C, ActorGuns = 0x1A4;
constexpr u32 Life = LifeLeft;
constexpr u32 LifeDie = 0x88;                   // its method (life, 1, 0)
constexpr GameAddr EnemyLifeVtable{0x6D347C}, BossLifeVtable{0x6D1514}, LarvaLifeVtable{0x6DB878};
constexpr u32 GunOwner = 0x0C, GunFire = 0x18;
constexpr u32 BeamGroups = 0x6C, BeamGroupCount = 0x70, BeamGroupSize = 0x18, Missiles = 0x84, MissileCount = 0x88;
// The fire methods of the gun classes
constexpr std::array<GameAddr, 8> Fires{{{0x24EBB0}, {0x2DC420}, {0x2788CC}, {0x2B07D0}, {0x2B17E8}, {0x2C3A80}, {0x2CEB10}, {0x5959C4}}};
constexpr GameAddr AimDirection{0x5A63F4};      // (aim component, kind, &direction)
constexpr u32 ShotWords = 4;                    // of the structure a shot is called with

bool on = false, trace = false;
bool repeating = false;   // a shot of the partner's is being called: not one of this player's
bool sharing = false;     // a partner is in this area: else the hooks do nothing (the spawn points are always noted)
bool asking = false;      // the game's aim is asked by the port

struct Shot { u32 at_ms = 0, gun = 0; bool ball = false; std::array<u32, ShotWords> words{}; bool aimed = false; std::array<float, 3> way{}; };
std::vector<Shot> fired;        // this player's, since the last tick
std::deque<Shot> coming;        // the partner's, until their moment
Shot current;                   // ...the one being repeated

std::map<std::string, Enemy> enemies;   // by their spawn point's name

u32 Milliseconds() { return static_cast<u32>(static_cast<unsigned long long>(Now() * 1000)); }

void FireHook(CPU* c) {
    if (!sharing || repeating || fired.size() > 64) return;
    const u32 gun = c->r[0], how = c->r[1];
    if (!ValidRange(gun, 0x40) || !ValidRange(how, ShotWords * 4)) return;
    const u32 owner = rd32(gun + GunOwner);
    const bool ball = owner == Held(BallHandle);
    if (!owner || (!ball && owner != Held(SamusHandle))) return;
    Shot shot;
    shot.at_ms = Milliseconds();
    shot.gun = rd32(gun);
    shot.ball = ball;
    for (u32 i = 0; i < ShotWords; ++i) shot.words[i] = rd32(how + i * 4);
    fired.push_back(shot);
}

// The direction of a shot being fired: this player's is noted, the partner's answered
void AimHook(CPU* c) {
    const u32 aim = c->r[0], out = c->r[2];
    if (!sharing || asking || !ValidRange(out, 12)) return;
    if (repeating) {
        if (!current.aimed) return;
        for (u32 i = 0; i < 3; ++i) Wf(out + i * 4, current.way[i]);
        c->r[15] = c->r[14] & ~1u;
        c->thumb = c->r[14] & 1;
        return;
    }
    if (fired.empty() || fired.back().aimed || !ValidRange(aim, 12) || rd32(aim + ComponentActor) != Held(PlayerHandle)) return;
    const float zero[3] = {};
    const u32 at = Put(zero, sizeof zero);
    asking = true;
    CallGame(c, AimDirection, {{aim, c->r[1], at}, {}});
    asking = false;
    Shot& shot = fired.back();
    for (u32 i = 0; i < 3; ++i) shot.way[i] = Rf(at + i * 4);
    shot.aimed = std::isfinite(shot.way[0]) && std::isfinite(shot.way[1]) && std::isfinite(shot.way[2]);
}

void SpawnHook(CPU* c) {
    const u32 point = c->r[0];
    if (!ValidRange(point, 0xA0)) return;
    const u32 actor = rd32(point + ComponentActor);
    const u32 name = ValidRange(actor, 0x40) ? rd32(actor + ActorName) : 0;
    const u32 text = Valid(name) ? rd32(name) : 0;
    if (!Valid(text) || enemies.size() > 512) return;
    const std::string spawned = Text(text, 100);
    Enemy& enemy = enemies[spawned];
    enemy = Enemy{};
    enemy.point = point;
    if (!FoeMayCome(spawned)) {   // dead in the world both share: not made
        c->r[0] = 0;
        c->r[15] = c->r[14] & ~1u;
        c->thumb = c->r[14] & 1;
    }
}

// The partner's shots take nothing: their damage came from the partner's game
void EnemyHit(CPU* c) {
    if (!sharing) return;
    const u32 hit = c->r[1];
    if (!ValidRange(hit, 0x10)) return;
    const u32 by = rd32(hit + HitBy);
    if (trace) std::fprintf(stderr, "coop: a hit of %.1f by %08x%s\n", Rf(hit + HitDamage), static_cast<unsigned>(by), IsPartner(by) ? " (the partner)" : "");
    if (IsPartner(by)) Wf(hit + HitDamage, 0.f);
}

}   // namespace

std::map<std::string, Enemy>& Enemies() { return enemies; }
bool OrdinaryLife(u32 life) { return KindOfFoe(rd32(life + ComponentActor)) == FoeKind::Common; }

// An enemy's life component; 0 when it is gone
u32 LifeOf(Enemy& enemy) {
    if (!ValidRange(enemy.point, 0xA0)) return 0;
    const u32 handle = rd32(enemy.point + SpawnPointActor);
    const u32 actor = ValidRange(handle, 12) ? rd32(handle + 8) : 0;
    const u32 life = ValidRange(actor, ActorLife + 4) ? rd32(actor + ActorLife) : 0;
    if (!ValidRange(life, 0x60) || rd32(life + ComponentActor) != actor) return 0;
    const u32 kind = rd32(life);
    if (kind != EnemyLifeVtable && kind != BossLifeVtable && kind != LarvaLifeVtable) return 0;
    if (enemy.actor != actor) { enemy.actor = actor; enemy.known = false; }
    return life;
}

namespace {

void PutU32(std::string& out, u32 v) { out.append(reinterpret_cast<const char*>(&v), 4); }
u32 GetU32(const std::string& in, std::size_t& at) { u32 v = 0; if (at + 4 <= in.size()) std::memcpy(&v, in.data() + at, 4); at += 4; return v; }
void PutFloat(std::string& out, float f) { u32 bits; std::memcpy(&bits, &f, 4); PutU32(out, bits); }
float GetFloat(const std::string& in, std::size_t& at) { const u32 bits = GetU32(in, at); float f; std::memcpy(&f, &bits, 4); return f; }

// What an enemy lost here, and what it has left here (0 or less: it is dead)
void SayHit(const std::string& area, const std::string& name, float lost, float left, bool ordinary) {
    std::string message(1, static_cast<char>(HitMessage));
    PutU32(message, NameHash(area));
    PutFloat(message, lost);
    PutFloat(message, left);
    PutU32(message, ordinary);
    message += name;
    coop_net_say(message);
}

// The gun of the partner's actor that is of the same class
u32 GunLike(u32 actor, u32 gun_class) {
    const u32 guns = ValidRange(actor, ActorGuns + 4) ? rd32(actor + ActorGuns) : 0;
    if (!ValidRange(guns, 0xA4)) return 0;
    const auto look = [&](u32 list, u32 count) -> u32 {
        if (count > 16 || !ValidRange(list, count * 4)) return 0;
        for (u32 i = 0; i < count; ++i) {
            const u32 gun = rd32(list + i * 4);
            if (ValidRange(gun, 0x40) && rd32(gun) == gun_class && rd32(gun + GunOwner) == actor) return gun;
        }
        return 0;
    };
    const u32 groups = rd32(guns + BeamGroups), n = rd32(guns + BeamGroupCount);
    if (n <= 16 && ValidRange(groups, n * BeamGroupSize))
        for (u32 i = 0; i < n; ++i)
            if (const u32 gun = look(rd32(groups + i * BeamGroupSize), rd32(groups + i * BeamGroupSize + 4))) return gun;
    return look(rd32(guns + Missiles), rd32(guns + MissileCount));
}

void Repeat(CPU* c, const Shot& shot) {
    const u32 actor = PartnerActor(shot.ball);
    const u32 gun = actor ? GunLike(actor, shot.gun) : 0;
    const u32 fire = gun ? rd32(rd32(gun) + GunFire) : 0;
    const bool ours = std::any_of(Fires.begin(), Fires.end(), [&](const GameAddr& f) { return f == fire; });
    u32 result = 0;
    if (ours) {
        current = shot;
        repeating = true;
        result = CallGame(c, fire, {{gun, Put(shot.words.data(), ShotWords * 4)}, {}});
        repeating = false;
    }
    if (trace) std::fprintf(stderr, "coop: the partner's shot of %08x: gun %08x, %u\n", static_cast<unsigned>(shot.gun), static_cast<unsigned>(gun), static_cast<unsigned>(result));
}

}   // namespace

void FightStart() {
    trace = std::getenv("PWR_COOP_TRACE") != nullptr;
    for (const GameAddr& at : Fires) {
        if (!u32{at} || (rd32(at) >> 16) != 0xE92D) { std::fprintf(stderr, "coop: the guns are not this game's: the partner's shots are left out\n"); return; }
    }
    if (!u32{SpawnPointSpawn} || !u32{EnemyDamage} || (rd32(SpawnPointSpawn) >> 16) != 0xE92D || (rd32(EnemyDamage) >> 16) != 0xE92D) return;
    on = rt_add_call_hook(SpawnPointSpawn, SpawnHook) && rt_add_call_hook(EnemyDamage, EnemyHit);
    for (const GameAddr& at : Fires) on = on && rt_add_call_hook(at, FireHook);
    on = on && u32{AimDirection} && (rd32(AimDirection) >> 16) == 0xE92D && rt_add_call_hook(AimDirection, AimHook);
    if (!on) std::fprintf(stderr, "coop: no hooks left for the fights\n");
}

void FightReset() { enemies.clear(); coming.clear(); fired.clear(); }

void FightTick(CPU* c, const std::string& area, bool together) {
    if (!on) return;
    sharing = together;
    static std::string last_area;
    if (area != last_area) { last_area = area; FightReset(); }
    for (const Shot& shot : fired) {
        if (trace) std::fprintf(stderr, "coop: a shot of %08x%s: %08x %08x %08x %08x\n", static_cast<unsigned>(shot.gun), shot.ball ? " (ball)" : "", static_cast<unsigned>(shot.words[0]),
                                static_cast<unsigned>(shot.words[1]), static_cast<unsigned>(shot.words[2]), static_cast<unsigned>(shot.words[3]));
        if (!together) continue;
        std::string message(1, static_cast<char>(ShotMessage));
        PutU32(message, NameHash(area)); PutU32(message, shot.at_ms); PutU32(message, shot.gun); PutU32(message, shot.ball);
        for (const u32 word : shot.words) PutU32(message, word);
        PutU32(message, shot.aimed);
        for (const float way : shot.way) { u32 bits; std::memcpy(&bits, &way, 4); PutU32(message, bits); }
        coop_net_say(message);
    }
    fired.clear();
    // what the enemies lost here
    for (auto& [name, enemy] : enemies) {
        const u32 at = LifeOf(enemy);
        if (!at) {
            if (enemy.known && enemy.actor && enemy.life > 0) enemy.known = false;
            continue;
        }
        const float now = Rf(at + Life);
        if (!std::isfinite(now)) continue;
        const float lost = enemy.life - now;
        if (enemy.known && lost > .01f && together) {
            SayHit(area, name, lost, now, OrdinaryLife(at));
            if (trace) std::fprintf(stderr, "coop: %s lost %.1f, %.1f left\n", name.c_str(), lost, now);
        }
        if (enemy.known && enemy.life > 0 && now <= 0) FoeDied(c, name, OrdinaryLife(at));
        enemy.life = now;
        enemy.known = true;
    }
    // the partner's shots, at the moment her pose shows
    const double clock = PartnerClock();
    while (!coming.empty() && static_cast<s32>(static_cast<u32>(static_cast<long long>(clock * 1000)) - coming.front().at_ms) >= 0) {
        const Shot shot = coming.front();
        coming.pop_front();
        Repeat(c, shot);
        if (k_abandoned()) return;
    }
}

void FightMessage(CPU* c, const std::string& message, const std::string& area) {
    std::size_t at = 1;
    if (!on || GetU32(message, at) != NameHash(area)) return;   // in another area by now
    if (static_cast<u8>(message[0]) == ShotMessage) {
        Shot shot;
        shot.at_ms = GetU32(message, at); shot.gun = GetU32(message, at); shot.ball = GetU32(message, at) != 0;
        for (u32& word : shot.words) word = GetU32(message, at);
        shot.aimed = GetU32(message, at) != 0;
        for (float& way : shot.way) { const u32 bits = GetU32(message, at); std::memcpy(&way, &bits, 4); if (!(std::fabs(way) <= 2.f)) shot.aimed = false; }
        if (at == message.size() && coming.size() < 64) coming.push_back(shot);
        return;
    }
    const float lost = GetFloat(message, at);
    const float there = GetFloat(message, at);   // what it has left in the partner's game
    const bool ordinary = GetU32(message, at) != 0;
    if (at >= message.size() || !(lost >= 0) || !(lost < 1e6f) || !std::isfinite(there)) return;
    const std::string name = message.substr(at, 100);
    if (there <= 0) FoeDied(c, name, ordinary);
    const auto it = enemies.find(name);
    if (it == enemies.end()) return;
    const u32 life = LifeOf(it->second);
    if (!life) return;
    const float here = Rf(life + Life);
    if (!(here > 0)) return;   // already dying here: the game is at it, and the partner was told by this game's own hit
    const float left = here - lost;
    if (trace) std::fprintf(stderr, "coop: the partner took %.1f from %s, %.1f left here, %.1f there\n", lost, name.c_str(), left, there);
    if (left > 0 && there > 0) {
        Wf(life + Life, left);
        it->second.life = left;
        it->second.known = true;
        return;
    }
    FoeDied(c, name, ordinary);
    it->second.life = 0;
    it->second.known = false;
    CallGame(c, rd32(rd32(life) + LifeDie), {{life, 1, 0}, {}});
    if (there > 0) SayHit(area, name, 0, 0, ordinary);   // its last life went only here: it dies in the partner's game as well
}

// (tests) the enemies known in this area: spawn point, its enemy's name, life (-1: none now) and where it is, each ending in ;
std::string EnemyText() {
    std::string out;
    for (auto& [name, enemy] : enemies) {
        const u32 life = LifeOf(enemy);
        const u32 actor_name = life && ValidRange(enemy.actor, ActorName + 4) ? rd32(enemy.actor + ActorName) : 0;
        const u32 text = Valid(actor_name) ? rd32(actor_name) : 0;
        char line[64];
        std::snprintf(line, sizeof line, "\t%.5f\t%08x;", life ? Rf(life + Life) : -1.f, static_cast<unsigned>(life + Life));
        out += name + "\t" + (Valid(text) ? Text(text, 100) : std::string("-")) + line;
    }
    return out;
}

// A Metroid died in the partner's game: the one fought here dies as well, as the game has it. False when none is
bool FightKillBoss(CPU* c) {
    return Lua(c, "local b = Game.GetBoss() if b == nil then return 'none' end Game.KillCurrentBoss() return 'killed'") == "killed";
}

}   // namespace coop
