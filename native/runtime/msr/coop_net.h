// The co-op link between two players (coop_net.cpp) and what they send each other (coop.cpp fills and reads it).
#pragma once
#include <bit>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

constexpr char CoopMagic[5] = "MSCO";
constexpr std::uint8_t CoopVersion = 6;   // both players need the same: raised with any change to what they send each other

#pragma pack(push, 1)
struct CoopHeader {
    char magic[4];
    std::uint8_t version;
    std::uint8_t kind;   // CoopKind
    std::uint16_t size;  // the whole datagram
    std::uint32_t number;   // counts up with each datagram sent
    std::uint32_t time_ms;  // the sender's clock
};
enum CoopKind : std::uint8_t { CoopState = 1, CoopFoesKind = 2 };

constexpr int CoopMaxBones = 40;
enum CoopFlags : std::uint8_t {
    CoopInPlay = 1,   // in a level (else the rest means nothing)
    CoopBall = 2,     // the Morph Ball, not Samus
};
// A player as shown, once a game frame. The bones follow it: 12 numbers each, the matrix's rows; the turn in
// 1/8192ths, the offset (every fourth) in 1/64ths
struct CoopPlayer {
    CoopHeader header;
    std::uint32_t area;   // its name's hash
    std::uint8_t flags;
    std::uint8_t bones;
    float position[3];
    float yaw;
};
// The enemies this game drives (coop_foes.cpp), 30 times a second: `count` of the second, each followed by its bones: the
// turn as a quaternion in 1/32767ths, the offset in 1/32nds, 7 numbers of 16 bits
constexpr int CoopFoeBones = 64;
struct CoopFoes {
    CoopHeader header;
    std::uint32_t area;   // its name's hash
    std::uint8_t count;
};
struct CoopFoe {
    std::uint32_t name;   // its spawn point's hash
    std::uint16_t turn;   // counts the times it changed hands
    std::uint8_t flags;
    std::uint8_t bones;
    float position[3];
    float angles[3];
};
#pragma pack(pop)

// Players on Windows, Linux, macOS and Android play together: what goes between them is these structures and numbers
// copied as they are in memory (the messages' too: 32-bit words, floats as their bits), so every build must lay them out
// alike. A compiler that would not stops here, not in a game that misreads its partner.
static_assert(sizeof(CoopHeader) == 16 && sizeof(CoopPlayer) == 38 && sizeof(CoopFoes) == 21 && sizeof(CoopFoe) == 32, "the co-op datagrams' layout");
static_assert(std::endian::native == std::endian::little, "co-op sends numbers as they are in memory: little-endian");
static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4, "co-op sends floats as their bits");

constexpr float CoopTurnUnit = 8192.f, CoopOffsetUnit = 64.f;
constexpr int CoopMaxDatagram = sizeof(CoopPlayer) + CoopMaxBones * 12 * 2;   // 998 bytes: below any network's limit

// How the two find each other: the gminustwo ports' room service gives the host a six-character code, and the one who
// joins types it. Nothing else to set up: no address, no port to open.
struct CoopLink {
    bool host = false;
    std::string code;      // joining: the host's room code (coop_net_clean_code); hosting: none, the service gives one
    bool direct = false;   // a direct connection where one works (faster on one network), else only through the relay
    bool listed = false;   // hosting: in the list of open games, under `name`; anyone with msr2ds can join
    std::string name;
    std::string token;     // joining from the game: what the launcher left with (coop_net_coming_back)
    bool local = false;    // the partner's game is on this computer (local_coop.h): none of the above
};
// A game in the list of open games
struct CoopRoom {
    std::string code, name;
    int players = 1, max = 2;
    bool same = true;      // the same co-op as this one's: another version of msr2ds cannot join
};

// The link runs on a thread of its own, so a game that is loading or paused does not lose its partner. All of these
// return at once.
bool coop_net_available();                 // built with online co-op's libraries (tools/build_netdeps.sh)
std::string coop_net_clean_code(const std::string& typed);   // the code in it, upper case, no spaces; empty for none
bool coop_net_open(const CoopLink& link);
void coop_net_close();                     // tells the partner, after what is on its way to them
bool coop_net_linked();                    // a partner is there (heard in the last seconds)
bool coop_net_local();                     // the link is to a game on this computer
unsigned coop_net_partner();               // counts the partners so far: a new number is another one, or its game started anew
std::string coop_net_code();               // hosting: the room's code, once the service gave it (else empty)
std::string coop_net_status();             // in words, for the menu
bool coop_net_failed();                    // it stopped trying (the status says why): a wrong code, another version...
std::vector<CoopRoom> coop_net_rooms();    // the open games (the list keeps coming while this is asked, every few seconds)
void coop_net_coming_back(const std::string& token);   // joining from the launcher, leaving: the host keeps the place for
                                                       // the game started with `token` (CoopLink::token)
// What this player shows: only the newest matters, may get lost
void coop_net_send(const void* data, int size);
int coop_net_receive(void* data, int size);   // the next datagram from the partner: its size, 0 for none
// Messages: all arrive, once and in order. Those whose first byte is CoopService or more come out of a queue of their
// own: they are answered at any time, the others only in play
constexpr unsigned char CoopService = 0x40;
void coop_net_say(const std::string& message);
bool coop_net_hear(std::string& message, bool service = false);
