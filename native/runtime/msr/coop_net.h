// The co-op link between two players (coop_net.cpp) and what they send each other (coop.cpp fills and reads it).
#pragma once
#include <bit>
#include <cstdint>
#include <limits>
#include <string>

constexpr char CoopMagic[5] = "MSCO";
constexpr std::uint8_t CoopVersion = 4;   // both players need the same: raised with any change to the structures below

#pragma pack(push, 1)
struct CoopHeader {
    char magic[4];
    std::uint8_t version;
    std::uint8_t kind;   // CoopKind
    std::uint16_t size;  // the whole datagram
    std::uint32_t number;   // counts up with each datagram sent
    std::uint32_t time_ms;  // the sender's clock
};
enum CoopKind : std::uint8_t { CoopState = 1, CoopStream = 2, CoopBye = 3 };
// A piece of the stream of messages (coop_net_say), sent again until the other has it: also what keeps the link alive
// and tells each who the other is (a player whose game was started anew has another session)
struct CoopPiece {
    CoopHeader header;
    std::uint32_t session, partner;   // the sender's, and the one it knows of the other (0: none yet)
    std::uint32_t offset;             // of its bytes in the stream
    std::uint32_t have;               // how far the sender has the other's stream
    std::uint32_t seen_ms, held_ms;   // the newest time_ms it has of the other, and how long ago it came: the way there and back
};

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
#pragma pack(pop)

// Players on Windows, Linux, macOS and Android play together: what goes between them is these structures and numbers
// copied as they are in memory (the messages' too: 32-bit words, floats as their bits), so every build must lay them out
// alike. A compiler that would not stops here, not in a game that misreads its partner.
static_assert(sizeof(CoopHeader) == 16 && sizeof(CoopPiece) == 40 && sizeof(CoopPlayer) == 38, "the co-op datagrams' layout");
static_assert(std::endian::native == std::endian::little, "co-op sends numbers as they are in memory: little-endian");
static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4, "co-op sends floats as their bits");

constexpr float CoopTurnUnit = 8192.f, CoopOffsetUnit = 64.f;
constexpr int CoopMaxDatagram = sizeof(CoopPlayer) + CoopMaxBones * 12 * 2;   // 998 bytes: below any network's limit

// How the two find each other. With a connection server (tools/coop-server) the join code is enough; without one, the
// joining player needs the host's address, and the host's port must be open to it.
struct CoopLink {
    bool host = false;
    std::string code;      // the join code (coop_crypto.h): all that is sent is encrypted with a key made from it
    int port = 0;          // the host's own port, 0 for any
    std::string server;    // the connection server, "name" or "name:port"; empty for none
    std::string address;   // joining: the host's, "name" or "name:port"; empty with a server
    bool local = false;    // tests: on this computer only (127.0.0.1)
};
constexpr int CoopPort = 47800, CoopServerPort = 47801;

// The link runs on a thread of its own, so a game that is loading or paused does not lose its partner. All of these
// return at once.
bool coop_net_open(const CoopLink& link);
void coop_net_close();                     // tells the partner
bool coop_net_linked();                    // a partner is there (heard in the last seconds)
unsigned coop_net_partner();               // counts the partners so far: a new number is another one, or its game started anew
std::string coop_net_status();             // in words, for the menu
// What this player shows: only the newest matters, may get lost
void coop_net_send(const void* data, int size);
int coop_net_receive(void* data, int size);   // the next datagram from the partner: its size, 0 for none
// Messages: all arrive, once and in order. Those whose first byte is CoopService or more come out of a queue of their
// own: they are answered at any time, the others only in play
constexpr unsigned char CoopService = 0x40;
void coop_net_say(const std::string& message);
bool coop_net_hear(std::string& message, bool service = false);
