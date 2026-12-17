// The co-op link's encryption (coop_crypto.h).
#include <cstring>
#include <random>
#include "coop_crypto.h"
extern "C" void dump_sha256(const void* data, std::size_t size, std::uint8_t out[32]);   // dump.c

namespace {
constexpr char Alphabet[] = "ABCDEFGHJKMNPQRSTVWXYZ23456789";   // no I, L, O, U, 0, 1
constexpr std::size_t Symbols = sizeof Alphabet - 1, CodeLength = 12;

std::uint32_t Load(const std::uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<std::uint32_t>(p[3]) << 24; }
void Store(std::uint8_t* p, std::uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(v >> 8 * i); }
std::uint32_t Turn(std::uint32_t v, int n) { return v << n | v >> (32 - n); }
void Quarter(std::uint32_t* x, int a, int b, int c, int d) {
    x[a] += x[b]; x[d] = Turn(x[d] ^ x[a], 16); x[c] += x[d]; x[b] = Turn(x[b] ^ x[c], 12);
    x[a] += x[b]; x[d] = Turn(x[d] ^ x[a], 8); x[c] += x[d]; x[b] = Turn(x[b] ^ x[c], 7);
}
void Rounds(std::uint32_t x[16]) {
    for (int i = 0; i < 10; ++i) {
        Quarter(x, 0, 4, 8, 12); Quarter(x, 1, 5, 9, 13); Quarter(x, 2, 6, 10, 14); Quarter(x, 3, 7, 11, 15);
        Quarter(x, 0, 5, 10, 15); Quarter(x, 1, 6, 11, 12); Quarter(x, 2, 7, 8, 13); Quarter(x, 3, 4, 9, 14);
    }
}
void Begin(std::uint32_t s[16], const std::uint8_t key[32]) {
    s[0] = 0x61707865; s[1] = 0x3320646e; s[2] = 0x79622d32; s[3] = 0x6b206574;
    for (int i = 0; i < 8; ++i) s[4 + i] = Load(key + 4 * i);
}

// The stream for a 24-byte nonce: its key from the first 16 bytes, its nonce the last 8
struct Stream {
    std::uint32_t state[16];
    Stream(const CoopKey& key, const std::uint8_t* nonce) {
        std::uint8_t sub[32];
        coop_hchacha20(key.data(), nonce, sub);
        Begin(state, sub);
        state[12] = 0; state[13] = 0; state[14] = Load(nonce + 16); state[15] = Load(nonce + 20);
    }
    void Block(std::uint32_t counter, std::uint8_t out[64]) { state[12] = counter; coop_chacha20_block(state, out); }
    void Xor(const std::uint8_t* in, std::uint8_t* out, std::size_t size) {
        std::uint8_t block[64];
        for (std::size_t at = 0, n = 1; at < size; at += 64, ++n) {
            Block(static_cast<std::uint32_t>(n), block);
            for (std::size_t i = 0; i < 64 && at + i < size; ++i) out[at + i] = in[at + i] ^ block[i];
        }
    }
};
void Tag(Stream& stream, const std::uint8_t* sealed, std::size_t size, std::uint8_t tag[16]) {   // (no associated data)
    std::uint8_t first[64];
    stream.Block(0, first);
    std::string data(reinterpret_cast<const char*>(sealed), size);
    data.resize((size + 15) / 16 * 16, '\0');
    std::uint8_t lengths[16] = {};
    for (int i = 0; i < 8; ++i) lengths[8 + i] = static_cast<std::uint8_t>(static_cast<std::uint64_t>(size) >> 8 * i);
    data.append(reinterpret_cast<const char*>(lengths), 16);
    coop_poly1305(first, reinterpret_cast<const std::uint8_t*>(data.data()), data.size(), tag);
}
}   // namespace

void coop_chacha20_block(const std::uint32_t state[16], std::uint8_t out[64]) {
    std::uint32_t x[16];
    std::memcpy(x, state, sizeof x);
    Rounds(x);
    for (int i = 0; i < 16; ++i) Store(out + 4 * i, x[i] + state[i]);
}

void coop_hchacha20(const std::uint8_t key[32], const std::uint8_t nonce[16], std::uint8_t out[32]) {
    std::uint32_t x[16];
    Begin(x, key);
    for (int i = 0; i < 4; ++i) x[12 + i] = Load(nonce + 4 * i);
    Rounds(x);
    for (int i = 0; i < 4; ++i) { Store(out + 4 * i, x[i]); Store(out + 16 + 4 * i, x[12 + i]); }
}

void coop_poly1305(const std::uint8_t key[32], const std::uint8_t* data, std::size_t size, std::uint8_t tag[16]) {
    // five limbs of 26 bits
    const std::uint32_t r0 = Load(key) & 0x3ffffff, r1 = Load(key + 3) >> 2 & 0x3ffff03, r2 = Load(key + 6) >> 4 & 0x3ffc0ff,
                        r3 = Load(key + 9) >> 6 & 0x3f03fff, r4 = Load(key + 12) >> 8 & 0x00fffff;
    std::uint32_t h0 = 0, h1 = 0, h2 = 0, h3 = 0, h4 = 0;
    for (std::size_t at = 0; at < size; at += 16) {
        std::uint8_t b[17] = {};
        const std::size_t n = size - at < 16 ? size - at : 16;
        std::memcpy(b, data + at, n);
        b[n] = 1;
        h0 += Load(b) & 0x3ffffff; h1 += Load(b + 3) >> 2 & 0x3ffffff; h2 += Load(b + 6) >> 4 & 0x3ffffff;
        h3 += Load(b + 9) >> 6 & 0x3ffffff; h4 += Load(b + 12) >> 8 | static_cast<std::uint32_t>(b[16]) << 24;
        using W = std::uint64_t;
        const W s1 = W{r1} * 5, s2 = W{r2} * 5, s3 = W{r3} * 5, s4 = W{r4} * 5;
        const W d0 = h0 * W{r0} + h1 * s4 + h2 * s3 + h3 * s2 + h4 * s1;
        W d1 = h0 * W{r1} + h1 * W{r0} + h2 * s4 + h3 * s3 + h4 * s2;
        W d2 = h0 * W{r2} + h1 * W{r1} + h2 * W{r0} + h3 * s4 + h4 * s3;
        W d3 = h0 * W{r3} + h1 * W{r2} + h2 * W{r1} + h3 * W{r0} + h4 * s4;
        W d4 = h0 * W{r4} + h1 * W{r3} + h2 * W{r2} + h3 * W{r1} + h4 * W{r0};
        d1 += d0 >> 26; d2 += d1 >> 26; d3 += d2 >> 26; d4 += d3 >> 26;
        h0 = static_cast<std::uint32_t>(d0 & 0x3ffffff) + static_cast<std::uint32_t>(d4 >> 26) * 5;
        h1 = static_cast<std::uint32_t>(d1 & 0x3ffffff) + (h0 >> 26); h0 &= 0x3ffffff;
        h2 = d2 & 0x3ffffff; h3 = d3 & 0x3ffffff; h4 = d4 & 0x3ffffff;
    }
    std::uint32_t c = h1 >> 26; h1 &= 0x3ffffff; h2 += c; c = h2 >> 26; h2 &= 0x3ffffff; h3 += c; c = h3 >> 26; h3 &= 0x3ffffff;
    h4 += c; c = h4 >> 26; h4 &= 0x3ffffff; h0 += c * 5; c = h0 >> 26; h0 &= 0x3ffffff; h1 += c;
    std::uint32_t g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffff;
    std::uint32_t g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffff;
    std::uint32_t g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffff;
    std::uint32_t g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffff;
    const std::uint32_t g4 = h4 + c - (1u << 26), take = (g4 >> 31) - 1;   // all ones: h was at least the prime
    h0 = (h0 & ~take) | (g0 & take); h1 = (h1 & ~take) | (g1 & take); h2 = (h2 & ~take) | (g2 & take);
    h3 = (h3 & ~take) | (g3 & take); h4 = (h4 & ~take) | (g4 & take);
    const std::uint32_t w[4] = {h0 | h1 << 26, h1 >> 6 | h2 << 20, h2 >> 12 | h3 << 14, h3 >> 18 | h4 << 8};
    std::uint64_t f = 0;
    for (int i = 0; i < 4; ++i) { f += static_cast<std::uint64_t>(w[i]) + Load(key + 16 + 4 * i); Store(tag + 4 * i, static_cast<std::uint32_t>(f)); f >>= 32; }
}

std::string coop_seal(const CoopKey& key, const std::array<std::uint8_t, CoopNonceSize>& nonce, const void* data, std::size_t size) {
    std::string out(CoopSealSize + size, '\0');
    auto* bytes = reinterpret_cast<std::uint8_t*>(out.data());
    std::memcpy(bytes, nonce.data(), CoopNonceSize);
    Stream stream(key, nonce.data());
    stream.Xor(static_cast<const std::uint8_t*>(data), bytes + CoopNonceSize, size);
    Tag(stream, bytes + CoopNonceSize, size, bytes + CoopNonceSize + size);
    return out;
}

bool coop_unseal(const CoopKey& key, const void* sealed, std::size_t size, std::string& out) {
    if (size < CoopSealSize) return false;
    const auto* bytes = static_cast<const std::uint8_t*>(sealed);
    const std::size_t n = size - CoopSealSize;
    Stream stream(key, bytes);
    std::uint8_t tag[16], wrong = 0;
    Tag(stream, bytes + CoopNonceSize, n, tag);
    for (int i = 0; i < 16; ++i) wrong |= tag[i] ^ bytes[CoopNonceSize + n + i];
    if (wrong) return false;
    out.resize(n);
    stream.Xor(bytes + CoopNonceSize, reinterpret_cast<std::uint8_t*>(out.data()), n);
    return true;
}

std::string coop_code_new() {
    std::random_device random;   // (the system's: BCryptGenRandom or /dev/urandom)
    std::uniform_int_distribution<int> any(0, static_cast<int>(Symbols) - 1);
    std::string code;
    for (std::size_t i = 0; i < CodeLength; ++i) {
        if (i && i % 4 == 0) code += '-';
        code += Alphabet[any(random)];
    }
    return code;
}

std::string coop_code_clean(const std::string& typed) {
    std::string code;
    for (char c : typed) {
        if (c == '-' || c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (!c || !std::strchr(Alphabet, c) || code.size() == CodeLength + 2) return {};
        if (code.size() == 4 || code.size() == 9) code += '-';
        code += c;
    }
    return code.size() == CodeLength + 2 ? code : std::string();
}

CoopSecret coop_code_secret(const std::string& code) {
    std::uint8_t state[32];
    std::string text = "msr2ds co-op 1|" + code;
    dump_sha256(text.data(), text.size(), state);
    for (int i = 0; i < 60000; ++i) {
        std::uint8_t next[32 + 4];
        std::memcpy(next, state, 32);
        Store(next + 32, static_cast<std::uint32_t>(i));
        dump_sha256(next, sizeof next, state);
    }
    CoopSecret secret;
    std::uint8_t labeled[33], hash[32];
    std::memcpy(labeled, state, 32);
    labeled[32] = 'k'; dump_sha256(labeled, sizeof labeled, secret.key.data());
    labeled[32] = 'r'; dump_sha256(labeled, sizeof labeled, hash);
    std::memcpy(secret.room.data(), hash, secret.room.size());
    return secret;
}
