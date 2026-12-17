// The co-op link between two players (coop_net.cpp) and what they send each other (coop.cpp fills and reads it).
#pragma once
#include <cstdint>

constexpr char CoopMagic[5] = "MSCO";
constexpr std::uint8_t CoopVersion = 1;   // both players need the same: raised with any change to the structures below

#pragma pack(push, 1)
struct CoopHeader {
    char magic[4];
    std::uint8_t version;
    std::uint8_t kind;   // CoopKind
    std::uint16_t size;  // the whole datagram
    std::uint32_t number;   // counts up with each datagram sent
    std::uint32_t time_ms;  // the sender's clock
};
enum CoopKind : std::uint8_t { CoopState = 1 };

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

bool coop_net_open(bool host, int port);   // the host waits for a partner on the port, the other joins it
void coop_net_close();
bool coop_net_linked();                    // a partner is there (heard in the last seconds)
void coop_net_send(const void* data, int size);
int coop_net_receive(void* data, int size);   // the next datagram from the partner: its size, 0 for none
