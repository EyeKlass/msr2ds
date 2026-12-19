// What the co-op's parts share: the game's memory and functions, called on its own thread (coop_game.cpp).
#pragma once
#include <array>
#include <cstring>
#include <map>
#include <string>
#include <vector>
#include "common/common_types.h"
#include "cpu.h"
#include "release.h"
#include "coop_net.h"
extern "C" {
#include "kernel.h"
}

namespace coop {

// The game (North American addresses, release.h). Its script functions run in one Lua state; an actor is made by its
// manager from its class's name, as a level's spawn points do (0x204514).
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
constexpr GameAddr ActorPart{0x1E9878}, PartEnable{0x17F5A0};   // (actor, &name): a component, 0 if none; (component, on)
constexpr GameAddr SpawnerAt{0x76F260}, SpawnActor{0x1C8540};   // (spawner, name, &class, &flags): the actor
constexpr GameAddr SpawnFlags{0x706AF4};     // the flags a spawn point gives
constexpr GameAddr LayerAdd{0x1D7F6C};       // (layer, actor)
constexpr GameAddr SetPosition{0x1D73E0}, SetAngles{0x1D7200};   // (actor, &vector, 0), (actor, &vector)
constexpr GameAddr ModelVtable{0x6DC880}, EnemyModelVtable{0x6D7314};   // a Samus model component's; an enemy's
constexpr u32 ActorParts = 0x44, ActorPartCount = 0x48;   // its components
constexpr u32 EntityLayer = 0x60, EntityMatrix = 0x64, EntityModel = 0x160;   // the matrix: 3 rows of 4
constexpr u32 ModelInstance = 0x30, InstanceSkeleton = 0xF0, SkeletonBones = 0xB4, BoneStride = 0x40;
constexpr u32 SkeletonData = 0x44, DataBones = 0x3C;   // the skeleton's definition: a count first
// The skeleton's update (skeleton, force, seconds in s0) advances its animation unless SkeletonHeld, writes the pose it
// gives into the bone matrices if AnimatorDirty (or the rest pose, AnimatorReset), then makes the bones' places in the
// model and the skin's matrices from them unless the bone table says they are made (TableMade)
constexpr GameAddr SkeletonUpdate{0x1D54F4};
constexpr u32 SkeletonAnimator = 0xAC, SkeletonHeld = 0x2C0, AnimatorDirty = 0x38, AnimatorReset = 0x8C,
              TableMade = 0x28;
// The store of lasting progress (coop_progress.cpp): (store, &hash): a section, made if new; (section's table, &entry):
// a new entry; (data, offset, 0); (data, bytes, size, 1) at the place sought
constexpr GameAddr MinimapOf{0x1AE62C}, MapsRead{0x5106AC};   // (HUD): its minimap; (minimap, store): every area's map from the store,
constexpr u32 GameHud = 0x17FC;                                // as the game does when it reads a save; the HUD's handle in the game object
constexpr GameAddr StoreSection{0x1C5428}, StoreInsert{0x1DB920}, StoreSeek{0x1D1240}, StoreWrite{0x1D1378};

double Now();   // seconds, steady
bool Valid(u32 address);                   // a guest address the game was given
bool ValidRange(u32 at, u32 size);
float Rf(u32 a);
void Wf(u32 a, float f);
std::string Text(u32 at, u32 limit = 4096);   // a C string of the game's
u32 Put(const void* data, u32 size);          // data for the next calls, in guest memory of the port's own; its address
u32 PutText(const std::string& text);

struct Args {
    std::vector<u32> r;
    std::vector<float> s;
};
u32 CallGame(CPU* c, u32 function, const Args& args);   // a function of the game; its r0
u32 Name(CPU* c, const std::string& text, u32* slot = nullptr);   // an interned string (slot: where its pointer is)
std::string Lua(CPU* c, const std::string& code);       // runs it in the game's state; its value as text
std::string Quoted(const std::string& text);            // as a Lua string

u32 Held(u32 offset);        // the actor behind one of the game object's handles
u32 LevelLayer();            // 0 without a level
std::string AreaName(u32 layer);   // s010_area1; empty without one
u32 NameHash(const std::string& text);   // as the game hashes names: the CRC-32, inverted

bool GameFits();             // this is the game's code, with a place for all of the above in this release
void Note(const std::string& text);   // for the screen and the log

// coop_partner.cpp: the partner's Samus, each frame
void PartnerStart(int echo);
void PartnerTick(CPU* c, bool linked, u32 layer, const std::string& area);
u32 PartnerActor(bool ball);      // her actor in this level, 0 while not shown
bool IsPartner(u32 actor);
double PartnerClock();            // the moment, by the partner's clock, her pose shows now (seconds)
bool PartnerHere();               // she is in this area
bool PartnerAt(std::array<float, 3>& place);   // where she shows, false when she does not
bool PartnerStands();             // she shows, and is not the Morph Ball
void CoopStamp(CoopHeader& header, u8 kind, std::size_t size);   // a datagram's head: its number and time
u32 ModelBones(u32 actor, u32 most, u32* count, u32* skeleton = nullptr);   // an actor's bone matrices, 0 without a model
void PoseTaken(CPU* c, u32 skeleton);   // they were written: the model as they have it, its animation held
// coop_progress.cpp: the items, Metroids and events both share
void ProgressStart(bool host);
bool ProgressTick(CPU* c, const std::string& area, bool playing);   // false when no messages may be taken now
void ProgressMessage(CPU* c, const std::string& message, const std::string& area);
void ProgressReset();        // a save state was loaded
bool ProgressSynced();       // both have the same world
bool ProgressCheckpoint(std::string& area, std::string& start);   // this player's
// The messages' first byte (coop_net_say)
enum Message : u8 { HelloMessage = 1, WorldMessage = 2, NewsMessage = 3, ShotMessage = 4, HitMessage = 5, GoneMessage = 6, BoltMessage = 7, LooksMessage = 8, MapsMessage = 9 };
// coop_fight.cpp: the partner's shots, the enemies' life
void FightStart();
void FightReset();
void FightTick(CPU* c, const std::string& area, bool together);
void FightMessage(CPU* c, const std::string& message, const std::string& area);
bool FightKillBoss(CPU* c);
struct Enemy { u32 point = 0, actor = 0; float life = 0; bool known = false; };   // point: its spawn point
std::map<std::string, Enemy>& Enemies();   // this area's, by their spawn points' names: the same in both games
u32 LifeOf(Enemy& enemy);            // its life component (and its actor, in `enemy`); 0 when it is not there
bool OrdinaryLife(u32 life);         // not a Metroid's or a boss's
enum class FoeKind { Common, Metroid, Scripted };   // Scripted: the bosses whose fights are scripts in stages
FoeKind KindOfFoe(u32 actor);
u32 FoeDriven(u32 actor);            // the name's hash of an enemy this game drives for both; 0 for any other actor
u32 FoeActor(u32 name);              // and the actor of that name here, 0 without one
constexpr u32 LifeLeft = 0x38;       // in it: what is left
// coop_foes.cpp: the same enemies in the same places in both games
void FoesStart(bool hosting);
void FoesReset();
void FoesTick(CPU* c, u32 layer, const std::string& area, bool with_partner);
void FoesReceive(const u8* data, int size);
void FoesGone(CPU* c, const std::string& message, const std::string& area);
void FoeDied(CPU* c, const std::string& name, bool ordinary);   // not a boss
bool FoeMayCome(const std::string& name);
// coop_bolts.cpp: what those enemies shoot
void BoltsReset();
void BoltsTick(CPU* c, u32 layer, const std::string& area, bool with_partner);
void BoltsMessage(const std::string& message, const std::string& area);
// coop_looks.cpp: the partner's name and suit colors, and where they are on the screen
void LooksTick(bool linked, u32 partner);   // partner: which one, a new number for another (coop_net_partner)
void LooksTaken(const std::string& message);
std::string FoeText();               // (tests)
std::string ActorText();             // (tests)
std::string StoreText(int which);   // (tests) every value of one of the game's stores
std::string EnemyText();            // (tests) the enemies of this area that both fight, and their life

}   // namespace coop
