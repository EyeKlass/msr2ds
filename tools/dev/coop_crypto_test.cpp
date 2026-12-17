// Checks the co-op link's encryption (native/runtime/msr/coop_crypto.cpp) against the published test vectors:
//   g++ -std=c++20 -O2 -Inative/runtime/msr -Inative/runtime tools/dev/coop_crypto_test.cpp native/runtime/msr/coop_crypto.cpp <sha256> -o coop_crypto_test
#include <chrono>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include "coop_crypto.h"
static std::string Hex(const std::string& h) { std::string o; for (std::size_t i = 0; i + 1 < h.size(); i += 2) o += static_cast<char>(std::stoi(h.substr(i, 2), nullptr, 16)); return o; }
static int failed = 0;
static void Check(const char* what, bool good) { std::printf("%s %s\n", good ? "ok  " : "FAIL", what); failed += !good; }
template <typename T> static const std::uint8_t* U(const T& s) { return reinterpret_cast<const std::uint8_t*>(s.data()); }
int main() {
    // RFC 8439 2.5.2
    std::uint8_t tag[16];
    const std::string pk = Hex("85d6be7857556d337f4452fe42d506a80103808afb0db2fd4abff6af4149f51b"), pm = "Cryptographic Forum Research Group";
    coop_poly1305(U(pk), U(pm), pm.size(), tag);
    Check("Poly1305 (RFC 8439 2.5.2)", !std::memcmp(tag, Hex("a8061dc1305136c6c22b8baf0c0127a9").data(), 16));
    // RFC 8439 A.3, vectors 7 to 9: the carries at the prime
    struct { const char *key, *data, *tag; } edges[] = {
        {"0100000000000000000000000000000000000000000000000000000000000000", "fffffffffffffffffffffffffffffffff0ffffffffffffffffffffffffffffff11000000000000000000000000000000", "05000000000000000000000000000000"},
        {"0100000000000000000000000000000000000000000000000000000000000000", "fffffffffffffffffffffffffffffffffbfefefefefefefefefefefefefefefe01010101010101010101010101010101", "00000000000000000000000000000000"},
        {"0200000000000000000000000000000000000000000000000000000000000000", "fdffffffffffffffffffffffffffffff", "faffffffffffffffffffffffffffffff"}};
    for (const auto& e : edges) { const std::string k = Hex(e.key), d = Hex(e.data); coop_poly1305(U(k), U(d), d.size(), tag); Check("Poly1305 edge (RFC 8439 A.3)", !std::memcmp(tag, Hex(e.tag).data(), 16)); }
    // RFC 8439 2.3.2
    const std::string ck = Hex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
    std::uint32_t state[16] = {0x61707865, 0x3320646e, 0x79622d32, 0x6b206574};
    std::memcpy(state + 4, ck.data(), 32); state[12] = 1; std::memcpy(state + 13, Hex("000000090000004a00000000").data(), 12);
    std::uint8_t block[64]; coop_chacha20_block(state, block);
    Check("ChaCha20 block (RFC 8439 2.3.2)", !std::memcmp(block, Hex("10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c068030422aa9ac3d46c4ed2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e").data(), 64));
    // draft-irtf-cfrg-xchacha 2.2.1
    std::uint8_t sub[32]; coop_hchacha20(U(ck), U(Hex("000000090000004a0000000031415927")), sub);
    Check("HChaCha20 (draft-irtf-cfrg-xchacha 2.2.1)", !std::memcmp(sub, Hex("82413b4227b27bfed30e42508a877d73a0f9e4d58a74a853c12ec41326d3ecdc").data(), 32));
    // sealed and opened, every length; a bit changed anywhere is noticed
    CoopKey key{}; for (int i = 0; i < 32; ++i) key[i] = static_cast<std::uint8_t>(i * 7 + 1);
    std::array<std::uint8_t, CoopNonceSize> nonce{}; bool round = true, noticed = true;
    for (std::size_t n = 0; n < 300; ++n) {
        std::string text; for (std::size_t i = 0; i < n; ++i) text += static_cast<char>(i * 31 + n);
        nonce[23] = static_cast<std::uint8_t>(n); nonce[0] = static_cast<std::uint8_t>(n >> 8);
        std::string sealed = coop_seal(key, nonce, text.data(), n), out; round &= coop_unseal(key, sealed.data(), sealed.size(), out) && out == text;
        sealed[(n * 13) % sealed.size()] ^= static_cast<char>(1 << n % 8); noticed &= !coop_unseal(key, sealed.data(), sealed.size(), out);
    }
    Check("sealed and opened, 0 to 299 bytes", round); Check("a changed bit is noticed", noticed);
    std::set<std::string> codes; for (int i = 0; i < 1000; ++i) codes.insert(coop_code_new());
    const std::string code = *codes.begin(); std::string typed = " " + code.substr(0, 4) + code.substr(5, 4) + " " + code.substr(10); for (char& c : typed) c = static_cast<char>(std::tolower(c));
    Check("a thousand codes differ", codes.size() == 1000); Check("a code typed small, with spaces", coop_code_clean(typed) == code);
    Check("no code from something else", coop_code_clean("ABCD-EFGH").empty() && coop_code_clean("ABCD-EFGH-JKLMN").empty() && coop_code_clean("ABCD-EFGH-JKL0").empty());
    const auto t = std::chrono::steady_clock::now(); const CoopSecret a = coop_code_secret(code), b = coop_code_secret(code), c = coop_code_secret(*std::next(codes.begin()));
    Check("the same key from the same code only", a.key == b.key && a.room == b.room && a.key != c.key && a.room != c.room);
    std::printf("a code's key takes %.0f ms\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count() * 1000 / 3);
    std::puts(failed ? "FAILED" : "ALL PASS"); return failed;
}
