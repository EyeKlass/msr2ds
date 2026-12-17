// The co-op link between two players (coop_net.cpp) and what they send each other (coop.cpp fills and reads it).
#pragma once
#include <cstdint>
#include <string>

constexpr char CoopMagic[5] = "MSCO";
constexpr std::uint8_t CoopVersion = 2;   // both players need the same: raised with any change to the structures below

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

constexpr float CoopTurnUnit = 8192.f, CoopOffsetUnit = 64.f;
constexpr int CoopMaxDatagram = sizeof(CoopPlayer) + CoopMaxBones * 12 * 2;   // 1,002 bytes: below any network's limit

// The link runs on a thread of its own, so a game that is loading or paused does not lose its partner. All of these
// return at once.
bool coop_net_open(bool host, int port);   // the host waits for a partner on the port, the other joins it
void coop_net_close();                     // tells the partner
bool coop_net_linked();                    // a partner is there (heard in the last seconds)
unsigned coop_net_partner();               // counts the partners so far: a new number is another one, or its game started anew
// What this player shows: only the newest matters, may get lost
void coop_net_send(const void* data, int size);
int coop_net_receive(void* data, int size);   // the next datagram from the partner: its size, 0 for none
// Messages: all arrive, once and in order
void coop_net_say(const std::string& message);
bool coop_net_hear(std::string& message);
