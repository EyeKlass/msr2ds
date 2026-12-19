// The partner's Samus in this game's level (online co-op).
//
// She is an actor of Samus's own class with everything that plays switched off (input, movement, collision, weapons,
// life ...; with them on, a second Samus hung the game in its collision code), so it only shows: each frame it gets the
// position, the facing and the pose of the partner's Samus. A pose is her model's 28 bones, each a matrix relative to
// its parent (the model's skeleton, +0xB4), so aiming, melee and every blend come over as they looked. The Morph Ball is
// another actor of the game's, shown in Samus's place, so the partner has two as well. Each player sends what it shows
// once a game frame (coop_net.h); the other shows it a tenth of a second late, in between the two states around that
// moment, so a late or lost datagram does not make the partner jerk. In another area, the partner is hidden.
//
// PWR_COOP_ECHO=<frames> (tests only): the partner repeats Samus that many frames later, beside her.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include "coop_game.h"
#include "coop_net.h"
#include "msr/frame_rate.h"

namespace coop {
namespace {

// ---- Samus as she is shown ----
constexpr u32 MaxBones = CoopMaxBones;   // (her suits have 28)
struct Pose {
    bool ball = false;
    std::array<float, 3> position{};
    float yaw = 0;
    u32 bones = 0;
    std::array<std::array<float, 12>, MaxBones> bone{};
};

}   // namespace

// The bone matrices of an actor's model; 0 without one
u32 ModelBones(u32 actor, u32 most, u32* count, u32* owner) {
    const u32 model = Valid(actor + EntityModel) ? rd32(actor + EntityModel) : 0;
    if (!Valid(model) || (rd32(model) != ModelVtable && rd32(model) != EnemyModelVtable)) return 0;
    const u32 instance = rd32(model + ModelInstance);
    const u32 skeleton = Valid(instance + InstanceSkeleton) ? rd32(instance + InstanceSkeleton) : 0;
    const u32 data = Valid(skeleton + SkeletonBones) ? rd32(skeleton + SkeletonData) : 0;
    const u32 table = Valid(data + DataBones) ? rd32(data + DataBones) : 0;
    const u32 matrices = Valid(skeleton + SkeletonBones) ? rd32(skeleton + SkeletonBones) : 0;
    *count = Valid(table) ? rd32(table) : 0;
    if (owner) *owner = skeleton;
    return *count && *count <= most && Valid(matrices) && Valid(matrices + *count * BoneStride - 4) ? matrices : 0;
}

void PoseTaken(CPU* c, u32 skeleton) {
    wr8(skeleton + SkeletonHeld, 1);
    if (const u32 animator = rd32(skeleton + SkeletonAnimator); Valid(animator + AnimatorReset)) {
        wr8(animator + AnimatorDirty, 0);
        wr8(animator + AnimatorReset, 0);
    }
    wr8(rd32(rd32(skeleton + SkeletonData) + DataBones) + TableMade, 0);
    CallGame(c, SkeletonUpdate, {{skeleton, 1}, {0.f}});
}

namespace {

u32 Bones(u32 actor, u32* count, u32* owner = nullptr) { return ModelBones(actor, MaxBones, count, owner); }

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
    // Not while another level is on its way: a Samus made after it was asked for, before it is there, hangs the game as
    // the hatchling's maker does (2026-12-17: a partner whose first pose came in that moment, on a slow link)
    if (Lua(c, "return tostring((Game.IsLoadingScenario()) or (Game.IsLoadingScenarioPending()))") != "false") return false;
    u32 kind = 0;
    Name(c, p.kind, &kind);
    const u32 actor = CallGame(c, SpawnActor, {{spawner, Name(c, p.name), kind, SpawnFlags}, {}});
    if (!Valid(actor)) return false;
    const auto part = [&](const char* name) {
        u32 slot = 0;
        Name(c, name, &slot);
        const u32 component = CallGame(c, ActorPart, {{actor, slot}, {}});
        CallGame(c, DropName, {{slot}, {}});
        return component;
    };
    for (const char* name : {"INPUT", "MOVEMENT", "COLLISION", "GRAB", "FIRE", "GUN", "AIM", "ABILITY", "SPECIALENERGY", "PHASEDISPLACEMENT",
                             "DAMAGE", "LIFE", "ADNSCANNERUSER", "BABYHATCHLINGCREATION", "SCRIPT", "INVENTORY", "ANIMATION"})
        if (const u32 component = part(name)) CallGame(c, PartEnable, {{component, 0}, {}});
    // The part that makes Samus's Metroid hatchling is taken off her altogether. The game starts it whether it is on or
    // not, and with a second one the next level that loads gets slower with each frame until it hangs (2026-12-17: found
    // by leaving her parts out one by one; her other 22 do no harm).
    if (const u32 maker = part("BABYHATCHLINGCREATION")) {
        const u32 list = rd32(actor + ActorParts), count = rd32(actor + ActorPartCount);
        u32 kept = 0;
        for (u32 i = 0; i < count && count <= 64; ++i)
            if (const u32 component = rd32(list + i * 4); component != maker) wr32(list + 4 * kept++, component);
        if (kept + 1 == count) wr32(actor + ActorPartCount, kept);
    }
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
    PoseTaken(c, skeleton);
}

// Both players have the same items, so both wear the same suit. One the partner found is put on here: the game does that
// only where it is picked up (the models of all the suits are in memory from the file select on). Then the partner's
// actor gets what this player wears.
void SameSuit(CPU* c) {
    static double next = 0;
    if (Now() < next) return;
    next = Now() + 1;
    Lua(c, "local n = Game.GetPlayerName()\n"
           "local suit = (Game.GetItemAmount(n, 'ITEM_GRAVITY_SUIT') or 0) > 0 and 'Gravity' or (Game.GetItemAmount(n, 'ITEM_VARIA_SUIT') or 0) > 0 and 'Varia' or nil\n"
           "if suit then for _, a in ipairs({'Samus', 'morphball'}) do local e = Game.GetEntity(a) local now = e and e.MODELUPDATER.sModelAlias\n"
           "if e and (now == 'Default' or (now == 'Varia' and suit == 'Gravity')) then e.MODELUPDATER.sModelAlias = suit end end end\n"
           "for a, b in pairs({CoopPartner = 'Samus', CoopPartnerBall = 'morphball'}) do local p, m = Game.GetEntity(a), Game.GetEntity(b)\n"
           "if p and m and p.MODELUPDATER.sModelAlias ~= m.MODELUPDATER.sModelAlias then p.MODELUPDATER.sModelAlias = m.MODELUPDATER.sModelAlias end end");
}

// The partner as `pose` has it, or not at all
void ShowPartner(CPU* c, u32 layer, const Pose* pose) {
    for (Puppet& p : puppets) {
        const bool wanted = pose && pose->ball == (&p == &puppets[1]);
        if (!Find(c, p) && (!wanted || !Make(c, p, layer))) continue;
        Show(c, p, wanted);
        if (wanted) SetPose(c, p.actor, *pose);
    }
    if (pose) SameSuit(c);
}

// This player as shown now; false outside play
bool ReadPlayer(Pose& pose) {
    const u32 player = Held(PlayerHandle);
    if (!player) return false;
    pose.ball = player == Held(BallHandle);
    return (pose.ball || player == Held(SamusHandle)) && ReadPose(player, pose);
}

// ---- over the link ----
// The partner is shown so many seconds late: over the internet a tenth; on one computer, where nothing is late on the
// way, about two of the game's frames
double Late() { return coop_net_local() ? std::max(.04, 1.6 / std::max(MSR::FrameRate::target.load(std::memory_order_relaxed), 30)) : .1; }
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
    CoopStamp(player.header, CoopState, static_cast<std::size_t>(size));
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
        if (size > 5 && data[5] == CoopFoesKind) { FoesReceive(data.data(), size); continue; }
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
    const double at = Now() - clock_offset - Late();
    while (states.size() > 1 && states[1].at <= at) states.pop_front();
    const State& a = states.front();
    if (!a.in_play || a.area != area) return false;
    pose = a.pose;
    if (states.size() > 1 && states[1].in_play && states[1].area == area && states[1].at > a.at && at > a.at)
        pose = Between(a.pose, states[1].pose, static_cast<float>((at - a.at) / (states[1].at - a.at)));
    return true;
}

int echo = 0;
bool here = false;
std::array<float, 3> here_at{};
bool here_ball = false;
std::deque<Pose> echoes;

}   // namespace

void PartnerStart(int frames) { echo = frames; }
u32 PartnerActor(bool ball) { const Puppet& p = puppets[ball ? 1 : 0]; return here && p.shown == 1 ? p.actor : 0; }
bool IsPartner(u32 actor) { return actor && (actor == puppets[0].actor || actor == puppets[1].actor); }
double PartnerClock() { return Now() - clock_offset - Late(); }
bool PartnerHere() { return here; }
bool PartnerAt(std::array<float, 3>& place) { place = here_at; return here; }
bool PartnerStands() { return here && !here_ball; }
void CoopStamp(CoopHeader& header, u8 kind, std::size_t size) {
    std::memcpy(header.magic, CoopMagic, 4);
    header.version = CoopVersion;
    header.kind = kind;
    header.size = static_cast<u16>(size);
    header.number = ++sent;
    header.time_ms = static_cast<u32>(static_cast<unsigned long long>(Now() * 1000.0));
}

void PartnerTick(CPU* c, bool linked, u32 layer, const std::string& area) {
    Pose mine, theirs;
    const bool playing = !area.empty() && ReadPlayer(mine);
    if (linked) {
        Receive();
        Send(NameHash(area), playing ? &mine : nullptr);
        if (!layer || !playing) { here = false; return; }
        here = PartnerNow(NameHash(area), theirs);
        if (here) { here_at = theirs.position; here_ball = theirs.ball; }
        ShowPartner(c, layer, here ? &theirs : nullptr);
        static const bool trace = std::getenv("PWR_COOP_TRACE") != nullptr;   // (tests: how smoothly the partner moves)
        if (trace && here)
            std::fprintf(stderr, "coop: at %.2f ms partner %.3f %.3f%s, %d states held, me %.3f\n", Now() * 1000,
                         theirs.position[0], theirs.position[1], theirs.ball ? " ball" : "", static_cast<int>(states.size()),
                         mine.position[0]);
        return;
    }
    if (echo <= 0) return;
    if (!playing) { echoes.clear(); return; }
    echoes.push_back(mine);
    if (static_cast<int>(echoes.size()) <= echo) return;
    while (static_cast<int>(echoes.size()) > echo + 1) echoes.pop_front();
    theirs = echoes.front();
    theirs.position[0] += 250;
    ShowPartner(c, layer, &theirs);
}

}   // namespace coop
