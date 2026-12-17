// The co-op link's encryption: XChaCha20-Poly1305 (RFC 8439 with the 24-byte nonce of draft-irtf-cfrg-xchacha), with a key
// made from the join code. Checked against the published test vectors by tools/dev/coop_crypto_test.cpp.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

constexpr std::size_t CoopNonceSize = 24, CoopTagSize = 16, CoopSealSize = CoopNonceSize + CoopTagSize;
using CoopKey = std::array<std::uint8_t, 32>;

struct CoopSecret {
    CoopKey key{};                       // only the two players have it
    std::array<std::uint8_t, 8> room{};  // what the connection server knows the pair by; the key cannot be told from it
};
// Join codes: twelve letters and digits without the ones that look alike, about 59 bits
std::string coop_code_new();                      // "ABCD-EFGH-JKLM"
std::string coop_code_clean(const std::string& typed);   // as coop_code_new writes it; empty when it is none
CoopSecret coop_code_secret(const std::string& code);    // slow on purpose (some 20 ms): a code cannot be guessed in bulk

// nonce + encrypted data + tag; the nonce must never be used twice with a key
std::string coop_seal(const CoopKey& key, const std::array<std::uint8_t, CoopNonceSize>& nonce, const void* data, std::size_t size);
bool coop_unseal(const CoopKey& key, const void* sealed, std::size_t size, std::string& out);   // false: not from the other player

// (the parts, for the test)
void coop_chacha20_block(const std::uint32_t state[16], std::uint8_t out[64]);
void coop_hchacha20(const std::uint8_t key[32], const std::uint8_t nonce[16], std::uint8_t out[32]);
void coop_poly1305(const std::uint8_t key[32], const std::uint8_t* data, std::size_t size, std::uint8_t tag[16]);
