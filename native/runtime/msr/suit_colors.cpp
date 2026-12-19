// Samus's suit in the colors the player chose (src/msr/suit_colors.h, the menu's Suit colors page).
//
// The game paints each suit in its own textures (actors/characters/samus: samuspower_d, samusvaria_d, samusgravity_d,
// their Morph Balls' and the Fusion ones, with copies in the cutscenes, the ship's cockpit and the credits; the arm
// cannon's, samusweapon_d, is shared by the suits of a family). They are told by their bytes (CityHash64 of level 0: the
// same in the three releases), so a game mod's own suit is left as it is. The renderers ask as they upload a texture
// (msr_suit_texture), and again for the colors it should have now (msr_suit_look); a texture pack's version of one is
// colored on the pack's workers (textures.cpp msr_texture_suit).
//
// A texture has no layers: which part a texel is comes from its color. The parts of a suit are painted in colors far
// apart (an orange armor, a red helmet, green lights over a gray undersuit, which stays gray), except where a dark
// orange nears red: there the texels around it decide. A part then turns from the game's color for it to the player's:
// the hue by the difference, saturation and brightness in proportion, so the painted light and shade stay. The visor and
// the lights also glow, in a constant of the suit's material (msr_suit_glow).
//
// In online co-op the partner's Samus wears the same textures: her draws are told by where her model stands (msr_suit_who),
// and the renderers keep a second copy of each suit texture for them, in the colors the partner chose.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>
#include "common/cityhash.h"
#include "msr.h"
#include "msr/presentation.h"
#include "msr/suit_colors.h"

extern "C" float pica_vs_cf[96][4];   // the vertex shader's constants (pica_sw.c): c8 and c9 end in the model's place, x and y
namespace {

using namespace MSR::SuitColors;
using u8 = std::uint8_t;
using u32 = std::uint32_t;

// A texture: its suit, or for the arm cannon the family (CannonOf + 0 the suits, + 1 the Fusion suits)
constexpr int CannonOf = SuitCount;
struct Known { std::uint64_t hash; u32 size; int what; };
constexpr std::array<Known, 21> Textures{{
    {0x5D5F5858DB3D0009, 256, Power},         {0x5BD2EE916EAAAE9A, 64, Power},            // the body, the Morph Ball
    {0xCCBE6E65A523ACEF, 256, Varia},         {0x99F40E2D20F87CBA, 64, Varia},
    {0x93CC382B57E51C5D, 256, Gravity},       {0xC52B425084A4B13A, 128, Gravity},
    {0x9FBB4AB6CB7ABB09, 512, Gravity},       {0x70E03C5468DEE305, 512, Gravity},         // cutscenes, the credits
    {0xE4074E76DFC916B5, 256, Gravity},                                                   // the ship's cockpit
    {0x63208B3D10D41C58, 256, FusionPower},   {0xCA6BBC45F9CD4D68, 64, FusionPower},
    {0x2CAE5448196ECF9D, 256, FusionVaria},   {0xE8798C25CAC7E7EF, 64, FusionVaria},
    {0x8586654810576F50, 256, FusionGravity}, {0x972354F9DA3CA2ED, 128, FusionGravity},
    {0x3B3408455E566AC5, 256, FusionGravity},                                             // cutscenes
    {0xDAB4262EB94B6C65, 256, CannonOf},      {0x009685491B70C67F, 256, CannonOf},        // play, cutscenes
    {0x77FD63316AA32A44, 512, CannonOf},                                                  // the credits
    {0x9C191EBD71D15018, 128, CannonOf + 1},  {0x29B821E7324F4D6E, 128, CannonOf + 1},
}};

// 0 below a, 1 above b (or the other way round), smooth between
float Ramp(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}
// 1 inside [lo, hi] degrees (from -180), falling to 0 over `soft` outside each end
float Band(float hue, float lo, float hi, float lo_soft, float hi_soft) {
    return Ramp(lo - lo_soft, lo, hue) * Ramp(hi + hi_soft, hi, hue);
}

// How much a color belongs to each part of a suit (`what`: as Known), 0..1 each; `sure`: not near another part's colors
struct Share { std::array<float, PartCount> part{}; float sure = 1.f; };
Share ShareOf(int what, const Hsv& c) {
    Share s;
    const float h = c.h > 180.f ? c.h - 360.f : c.h;   // -180..180: reds around 0
    const float colored = what == CannonOf + 1 ? Ramp(.28f, .50f, c.s) : Ramp(.14f, .30f, c.s);   // (that cannon's grays are greenish)
    const auto red_or = [&](int other, float lo, float hi) {   // red below `lo`, the other part's orange above `hi`
        const float red = Band(h, -60.f, lo, 15.f, hi - lo);
        const float warm = Band(h, hi, 64.f, hi - lo, 8.f);
        s.part[Helmet] = red;
        s.part[other] = warm;
        if (h > lo - 4.f && h < hi + 4.f) s.sure = 0.f;
    };
    switch (what) {
    case Power:
    case Varia:
        red_or(Armor, 3.f, 12.f);
        s.part[Lights] = Band(h, 72.f, 170.f, 8.f, 10.f);
        break;
    case Gravity:
        red_or(Trim, 8.f, 18.f);
        s.part[Armor] = Band(h, -130.f, -70.f, 15.f, 10.f);
        s.part[Lights] = Band(h, 150.f, 180.f, 10.f, 1.f) + Band(h, -180.f, -150.f, 1.f, 10.f);
        break;
    case FusionPower: {
        red_or(Trim, 10.f, 24.f);
        const float blue = Band(h, 160.f, 180.f, 12.f, 1.f) + Band(h, -180.f, -130.f, 1.f, 15.f);
        const float glow = h > 0.f ? 1.f : Ramp(-167.f, -173.f, h);   // the visor's cyan beside the suit's blue
        if (h < -163.f) s.sure = 0.f;
        s.part[Lights] = blue * glow * Ramp(.40f, .60f, c.v);
        s.part[Armor] = blue - s.part[Lights];
        break;
    }
    case FusionVaria: {   // pink plates beside the red helmet: the same hue, paler
        const float red = Band(h, -50.f, 20.f, 15.f, 15.f), pale = std::max(Ramp(.80f, .68f, c.s), Ramp(-18.f, -26.f, h));
        s.part[Trim] = red * pale;
        s.part[Helmet] = red * (1.f - pale);
        if (red > 0.f && c.s > .55f && c.s < .92f) s.sure = 0.f;
        s.part[Armor] = Band(h, 68.f, 158.f, 12.f, 6.f);
        s.part[Lights] = Band(h, 164.f, 180.f, 6.f, 1.f) + Band(h, -180.f, -140.f, 1.f, 10.f);
        break;
    }
    case FusionGravity: {
        s.part[Helmet] = Band(h, -38.f, 40.f, 10.f, 10.f);
        s.part[Armor] = Band(h, -115.f, -48.f, 12.f, 10.f);
        const float blue = Band(h, 160.f, 180.f, 12.f, 1.f) + Band(h, -180.f, -127.f, 1.f, 12.f), glow = h > 0.f ? 1.f : Ramp(-172.f, -175.5f, h);
        if (h < -168.f) s.sure = 0.f;
        s.part[Lights] = blue * glow * Ramp(.60f, .80f, c.v);
        s.part[Trim] = blue - s.part[Lights];
        break;
    }
    case CannonOf: s.part[Cannon] = Band(h, 150.f, 180.f, 15.f, 1.f) + Band(h, -180.f, -155.f, 1.f, 15.f); break;
    case CannonOf + 1: s.part[Cannon] = Band(h, 72.f, 180.f, 15.f, 1.f) + Band(h, -180.f, -155.f, 1.f, 15.f); break;   // (a pack's may be teal)
    default: break;
    }
    float sum = 0.f;
    for (const float p : s.part) sum += p;
    const float scale = colored / std::max(sum, 1.f);
    for (float& p : s.part) p *= scale;
    // dark texels have little color to tell them by
    s.sure *= Ramp(.06f, .20f, c.v * c.s);
    return s;
}

// The shares of a texture's parts on a grid of at most 256x256, each the average of those around it by how colored they
// are: what a texel near two parts' colors goes by
struct Grid {
    u32 w = 0, h = 0;
    std::vector<std::array<float, PartCount>> share;

    Grid(int what, const u8* rgba, u32 tw, u32 th) {
        w = std::min(tw, 256u);
        h = std::min(th, 256u);
        const u32 kx = tw / w, ky = th / h, sx = std::max(kx / 4, 1u), sy = std::max(ky / 4, 1u);
        std::vector<std::array<float, PartCount + 1>> raw(std::size_t{w} * h);
        for (u32 y = 0; y < h; ++y)
            for (u32 x = 0; x < w; ++x) {
                u32 r = 0, g = 0, b = 0, n = 0;
                for (u32 j = 0; j < ky; j += sy)
                    for (u32 i = 0; i < kx; i += sx) {
                        const u8* p = rgba + (std::size_t{y * ky + j} * tw + x * kx + i) * 4;
                        r += p[0]; g += p[1]; b += p[2]; ++n;
                    }
                const float scale = 1.f / (255.f * static_cast<float>(n));
                const Hsv c = ToHsv(r * scale, g * scale, b * scale);
                const Share s = ShareOf(what, c);
                const float weight = c.v * c.s * (.15f + .85f * s.sure);
                auto& out = raw[std::size_t{y} * w + x];
                for (int i = 0; i < PartCount; ++i) out[i] = s.part[i] * weight;
                out[PartCount] = weight;
            }
        // a box of 5x5, its two passes
        const auto pass = [&](bool across) {
            auto from = raw;
            const int n = static_cast<int>(across ? w : h), lines = static_cast<int>(across ? h : w);
            for (int l = 0; l < lines; ++l)
                for (int i = 0; i < n; ++i) {
                    std::array<float, PartCount + 1> sum{};
                    for (int d = std::max(i - 2, 0); d <= std::min(i + 2, n - 1); ++d) {
                        const auto& v = from[across ? std::size_t(l) * w + d : std::size_t(d) * w + l];
                        for (int k = 0; k <= PartCount; ++k) sum[k] += v[k];
                    }
                    raw[across ? std::size_t(l) * w + i : std::size_t(i) * w + l] = sum;
                }
        };
        pass(true);
        pass(false);
        share.resize(raw.size());
        for (std::size_t i = 0; i < raw.size(); ++i)
            for (int k = 0; k < PartCount; ++k) share[i][k] = raw[i][PartCount] > 1e-5f ? raw[i][k] / raw[i][PartCount] : 0.f;
    }
    // at a place of the texture (0..1 each way)
    std::array<float, PartCount> At(float u, float v) const {
        const float x = std::clamp(u * w - .5f, 0.f, w - 1.f), y = std::clamp(v * h - .5f, 0.f, h - 1.f);
        const u32 x0 = static_cast<u32>(x), y0 = static_cast<u32>(y), x1 = std::min(x0 + 1, w - 1), y1 = std::min(y0 + 1, h - 1);
        const float fx = x - x0, fy = y - y0;
        const auto &a = share[std::size_t{y0} * w + x0], &b = share[std::size_t{y0} * w + x1], &c = share[std::size_t{y1} * w + x0],
                   &d = share[std::size_t{y1} * w + x1];
        std::array<float, PartCount> out;
        for (int k = 0; k < PartCount; ++k)
            out[k] = (a[k] * (1 - fx) + b[k] * fx) * (1 - fy) + (c[k] * (1 - fx) + d[k] * fx) * fy;
        return out;
    }
};

// the GX thread's: when each suit's body or Morph Ball was last drawn, and the suit each family's arm cannon goes by; for
// this player's Samus, and for a co-op partner's
struct Wearer { std::array<double, SuitCount> seen{}; std::array<int, 2> worn{Power, FusionPower}; };
std::array<Wearer, 2> wearers;
// where the two stood in the last frames (msr_suit_places)
struct Stood { std::array<std::array<float, 2>, 6> at{}; int count = 0; };
std::array<Stood, 2> stood;
std::mutex stood_lock;
std::atomic<bool> two{false};
// and where the suits' textures are
struct Place { u32 address; int texture; };
std::array<Place, 32> places{};
int place_count = 0;

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

int WornSuit(int who, int family) {
    auto& [seen, worn] = wearers[who];
    const double now = Now();
    if (now - seen[worn[family]] > .5) {   // (a co-op partner in another suit: the one seen first stays)
        for (int s = family * 3; s < family * 3 + 3; ++s)
            if (seen[s] > seen[worn[family]]) worn[family] = s;
    }
    return worn[family];
}

} // namespace

extern "C" int msr_suit_texture(const uint8_t* level0, uint32_t w, uint32_t h, int fmt) {
    if (fmt != 12 || w != h || w < 64 || w > 512 || (w & (w - 1))) return 0;   // ETC1, as they all are
    const std::uint64_t hash = Common::CityHash64(reinterpret_cast<const char*>(level0), std::size_t{w} * h / 2);
    for (std::size_t i = 0; i < Textures.size(); ++i)
        if (Textures[i].hash == hash && Textures[i].size == w) return static_cast<int>(i) + 1;
    return 0;
}

// coop_looks.cpp, each frame: where this player's Samus and the partner's are, while the partner shows
extern "C" void msr_suit_places(const float own[2], const float partner[2], int both) {
    const std::lock_guard<std::mutex> guard(stood_lock);
    two.store(both != 0, std::memory_order_relaxed);
    const float* place[2] = {own, partner};
    for (int w = 0; w < 2; ++w) {
        Stood& s = stood[w];
        if (!both) { s.count = 0; continue; }
        for (int i = 5; i > 0; --i) s.at[i] = s.at[i - 1];
        s.at[0] = {place[w][0], place[w][1]};
        s.count = std::min(s.count + 1, 6);
    }
}

// Whose Samus the draw about to be made is: 0 this player's, 1 the partner's. A model's place in the level is in the
// vertex shader's constants; the frames drawn run behind the game's, so it is looked for in the last few
extern "C" int msr_suit_who(void) {
    if (!two.load(std::memory_order_relaxed)) return 0;
    const float x = pica_vs_cf[8][3], y = pica_vs_cf[9][3];
    const std::lock_guard<std::mutex> guard(stood_lock);
    float nearest[2] = {1e9f, 1e9f};
    for (int w = 0; w < 2; ++w)
        for (int i = 0; i < stood[w].count; ++i)
            nearest[w] = std::min(nearest[w], std::hypot(stood[w].at[i][0] - x, stood[w].at[i][1] - y));
    return nearest[1] < nearest[0] && nearest[1] < 100.f;
}

extern "C" int msr_suit_known(uint32_t address) {
    for (int i = 0; i < place_count; ++i) if (places[i].address == address) return 1;
    return 0;
}

// The color a part of a suit should have: this player's choice, or the partner's. The partner may wear a suit of the other
// family (their own Fusion suit setting): theirs is then shown on the one drawn here
static int Chosen(int who, int suit, int part) {
    namespace P = MSR::Presentation;
    if (!who) return P::suit_colors[suit * PartCount + part].load(std::memory_order_relaxed) - 1;
    const int theirs = P::partner_suit.load(std::memory_order_relaxed);
    return P::partner_suit_colors[(theirs / 3 == suit / 3 ? suit : theirs) * PartCount + part].load(std::memory_order_relaxed) - 1;
}

extern "C" unsigned msr_suit_look(int texture, int who, int rgb[MSR_SUIT_PARTS]) {
    static_assert(MSR_SUIT_PARTS == PartCount);
    const int what = Textures[texture - 1].what;
    const bool cannon = what >= CannonOf;
    if (!cannon) {
        wearers[who].seen[what] = Now();
        if (!who) MSR::Presentation::suit_worn.store(what, std::memory_order_relaxed);
    }
    const int suit = cannon ? WornSuit(who, what - CannonOf) : what;
    unsigned version = 2166136261u, changed = 0;
    for (int p = 0; p < PartCount; ++p) {
        rgb[p] = (p == Cannon) == cannon ? Chosen(who, suit, p) : -1;
        changed |= rgb[p] >= 0;
        version = (version ^ static_cast<unsigned>(rgb[p] + 1)) * 16777619u;
    }
    return changed ? version | 1u : 0u;
}

extern "C" void msr_suit_at(uint32_t address, int texture) {
    for (int i = 0; i < place_count; ++i) {
        if (places[i].address != address) continue;
        if (texture) places[i].texture = texture;
        else places[i] = places[--place_count];
        return;
    }
    if (!texture) return;
    if (place_count == static_cast<int>(places.size())) place_count = 0;   // (more than there are: from anew)
    places[place_count++] = {address, texture};
}

extern "C" void msr_suit_glow(uint8_t* fsu, int who) {
    if (!place_count) return;
    const auto reg = [fsu](u32 r) { u32 v; std::memcpy(&v, fsu + (r - 0x040) * 4, 4); return v; };
    int texture = 0;
    for (const u32 r : {0x085u, 0x095u, 0x09Du})
        for (int i = 0; i < place_count && !texture; ++i)
            if (places[i].address == reg(r)) texture = places[i].texture;
    if (!texture) return;
    const int what = Textures[texture - 1].what;
    if (what >= CannonOf) return;   // (its glow tells the beam: the game's)
    const int rgb = Chosen(who, what, Lights);
    if (rgb < 0) return;
    for (const u32 stage : {0x0C0u, 0x0C8u, 0x0D0u, 0x0D8u, 0x0F0u, 0x0F8u}) {
        // the constant laid over the rest where the suit's second texture (samus..._a) has green: the visor and the lights
        if ((reg(stage + 2) & 15) != 4 || (reg(stage) & 15) != 0xE || (reg(stage) >> 8 & 15) != 4) continue;
        u8* c = fsu + (stage + 3 - 0x040) * 4;
        const int most = std::max({c[0], c[1], c[2]});   // (as bright as the game has it now)
        for (int k = 0; k < 3; ++k) c[k] = static_cast<u8>((rgb >> (16 - 8 * k) & 255) * most / 255);
    }
}

extern "C" void msr_suit_recolor(int texture, const int rgb[MSR_SUIT_PARTS], uint8_t* rgba, uint32_t w, uint32_t h) {
    const int what = Textures[texture - 1].what;
    const int suit = what >= CannonOf ? (what - CannonOf) * 3 : what;
    struct Turn { bool on = false; float s = 1, v = 1, to = 0, from = 0; };
    std::array<Turn, PartCount> turn;
    for (int p = 0; p < PartCount; ++p) {
        if (rgb[p] < 0) continue;
        const Hsv from = ToHsv(GameColors[suit][p]), to = ToHsv(rgb[p]);
        turn[p] = {true, to.s / std::max(from.s, .05f), to.v / std::max(from.v, .05f), to.h, from.h};
    }
    const Grid grid(what, rgba, w, h);
    u32 last = 0xFFFFFFFFu;   // (neighbors are often the same color)
    Hsv c{};
    Share own;
    for (u32 y = 0; y < h; ++y) {
        for (u32 x = 0; x < w; ++x) {
            u8* px = rgba + (std::size_t{y} * w + x) * 4;
            const u32 value = px[0] | px[1] << 8 | px[2] << 16;
            if (value != last) {
                last = value;
                c = ToHsv(px[0] / 255.f, px[1] / 255.f, px[2] / 255.f);
                own = ShareOf(what, c);
            }
            if (c.s < .14f) continue;
            std::array<float, PartCount> part = own.part;
            if (own.sure < 1.f) {   // by the texels around it, as colored as it is itself
                const auto around = grid.At((x + .5f) / w, (y + .5f) / h);
                const float colored = what == CannonOf + 1 ? Ramp(.28f, .50f, c.s) : Ramp(.14f, .30f, c.s);
                for (int p = 0; p < PartCount; ++p) part[p] += (std::min(around[p], 1.f) * colored - part[p]) * (1.f - own.sure);
            }
            float out[3] = {px[0] / 255.f, px[1] / 255.f, px[2] / 255.f};
            const float in[3] = {out[0], out[1], out[2]};
            for (int p = 0; p < PartCount; ++p) {
                if (!turn[p].on || part[p] <= 0.f) continue;
                // a part's own shades (the Varia Suit's orange and yellow) still differ a little
                const float off = std::clamp(std::remainder(c.h - turn[p].from, 360.f) * .35f, -12.f, 12.f);
                float made[3];
                FromHsv({std::fmod(turn[p].to + off + 720.f, 360.f), std::min(c.s * turn[p].s, 1.f), std::min(c.v * turn[p].v, 1.f)}, made);
                for (int k = 0; k < 3; ++k) out[k] += (made[k] - in[k]) * part[p];
            }
            for (int k = 0; k < 3; ++k) px[k] = static_cast<u8>(std::clamp(out[k], 0.f, 1.f) * 255.f + .5f);
        }
    }
}
