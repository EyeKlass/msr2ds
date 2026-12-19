// How the partner looks here (online co-op): their name and their suit's colors, and the way to them when they are out of
// the view.
//
// Each player's game tells the other its player's name (the CO-OP tab's), the suit colors they chose (suit_colors.h's
// text) and the suit they wear, once they are linked and again when any of it changes. The colors go to suit_colors.cpp,
// which gives them to the draws of the partner's Samus; the name goes to the arrow the overlay draws (Overlay::DrawPartner).
//
// Where she is on the screen: the world's draws are made with the camera's projection and view (the vertex shader's c0-c3
// and c4-c7, noted by pica_sw.c as they pass), widened as the picture is (msr_fov_gain, msr_world_scale). The 3DS's top
// screen lies on its side: clip y runs across the picture, clip x up it.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include "coop_game.h"
#include "coop_looks.h"
#include "coop_menu.h"
#include "msr.h"
#include "msr/presentation.h"

extern "C" {
float msr_fov_gain(float px);
void msr_world_scale(float* sx, float* sy);
}

namespace coop {
namespace {

namespace P = MSR::Presentation;
namespace C = MSR::SuitColors;

std::mutex lock;                 // all below: the game's, the GX and the window's thread
std::string partner_name;
float projection[2] = {};        // across the picture and up it
float view[12] = {};
double view_at = -10, partner_at = -10;
std::array<float, 3> partner_place{};
std::atomic<bool> wanted{false};   // a partner is in this area: the camera is noted

std::string Own() {
    C::Colors colors{};
    for (int i = 0; i < C::ColorCount; ++i) colors[i] = P::suit_colors[i].load(std::memory_order_relaxed) - 1;
    return coop_menu_own_name() + "\n" + std::to_string(std::max(P::suit_worn.load(std::memory_order_relaxed), 0)) + "\n" + C::ToText(colors);
}

}   // namespace

void LooksTick(bool linked, u32 partner) {
    static std::string said;
    static u32 said_to = 0;
    static double next = 0;
    std::array<float, 3> place{};
    const bool here = linked && PartnerAt(place);
    {
        const std::lock_guard<std::mutex> guard(lock);
        if (here) { partner_place = place; partner_at = Now(); }
        else partner_at = -10;
    }
    wanted.store(here, std::memory_order_relaxed);
    const u32 player = Held(PlayerHandle);
    const bool both = here && ValidRange(player, EntityMatrix + 48);
    const float own[2] = {both ? Rf(player + EntityMatrix + 12) : 0, both ? Rf(player + EntityMatrix + 28) : 0};
    msr_suit_places(own, place.data(), both);
    if (!linked) { said.clear(); return; }
    if (Now() < next && partner == said_to) return;
    next = Now() + .5;
    const std::string now = Own();
    if (now == said && partner == said_to) return;
    said = now;
    said_to = partner;
    coop_net_say(std::string(1, static_cast<char>(LooksMessage)) + now);
}

void LooksTaken(const std::string& message) {   // from another computer: each piece is checked as it is read
    if (message.size() > 2000) return;
    const std::size_t a = message.find('\n'), b = a == std::string::npos ? a : message.find('\n', a + 1);
    if (b == std::string::npos) return;
    const std::string name = coop_clean_name(message.substr(1, a - 1)), worn = message.substr(a + 1, b - a - 1);
    const C::Colors colors = C::FromText(message.substr(b + 1));
    for (int i = 0; i < C::ColorCount; ++i) P::partner_suit_colors[i].store(colors[i] + 1, std::memory_order_relaxed);
    P::partner_suit.store(worn.size() == 1 && worn[0] >= '0' && worn[0] < '0' + C::SuitCount ? worn[0] - '0' : 0, std::memory_order_relaxed);
    const std::lock_guard<std::mutex> guard(lock);
    if (name != partner_name) std::fprintf(stderr, "coop: the partner's name is known (%u letters)\n", static_cast<unsigned>(name.size()));
    partner_name = name;
}

}   // namespace coop

using namespace coop;

// pica_sw.c: a draw of the world as the scene's camera sees it
extern "C" int msr_view_wanted(void) { return wanted.load(std::memory_order_relaxed); }
extern "C" void msr_view_note(const float proj[16], const float world[16]) {
    const std::lock_guard<std::mutex> guard(lock);
    projection[0] = std::fabs(proj[4]);
    projection[1] = std::fabs(proj[1]);
    std::memcpy(view, world, sizeof view);
    view_at = Now();
}

CoopTag coop_partner_tag(float width, float height) {
    CoopTag tag;
    if (!wanted.load(std::memory_order_relaxed) || !msr_world_in_play() || !msr_single()) return tag;
    std::array<float, 3> at;
    float across, up, m[12];
    {
        const std::lock_guard<std::mutex> guard(lock);
        if (Now() - view_at > .5 || Now() - partner_at > .5) return tag;
        at = partner_place;
        across = projection[0];
        up = projection[1];
        std::memcpy(m, view, sizeof m);
        tag.name = partner_name.empty() ? "Partner" : partner_name;
    }
    at[1] += 90;   // her middle, from her feet
    const float x = m[0] * at[0] + m[1] * at[1] + m[2] * at[2] + m[3], y = m[4] * at[0] + m[5] * at[1] + m[6] * at[2] + m[7],
                z = -(m[8] * at[0] + m[9] * at[1] + m[10] * at[2] + m[11]);
    const float gain = msr_fov_gain(across);
    float sx = 1, sy = 1;
    msr_world_scale(&sx, &sy);
    if (!(gain > 0) || !std::isfinite(x) || !std::isfinite(y) || !(std::fabs(z) > 1.f)) return tag;
    const float h = across * gain * sy * x / std::fabs(z), v = up * gain * sx * y / std::fabs(z);
    const float out = std::max(std::fabs(h), std::fabs(v));
    if (z > 0 && out < 1.02f) return tag;        // in the view: she is there to be seen
    float top[4], panel[4];
    msr_single_layout(width, height, top, panel);
    const float k = 1 / std::max(out, .01f);
    tag.on = true;
    tag.alpha = std::clamp((out - 1.02f) / .06f, 0.f, 1.f);
    tag.dx = h * top[2];
    tag.dy = -v * top[3];
    tag.x = top[0] + top[2] * (.5f + .5f * .93f * h * k);
    tag.y = top[1] + top[3] * (.5f - .5f * .88f * v * k);
    const int suit = P::partner_suit.load(std::memory_order_relaxed);
    const int own = P::partner_suit_colors[suit * C::PartCount + C::Armor].load(std::memory_order_relaxed) - 1;
    tag.rgb = own >= 0 ? own : C::GameColors[suit][C::Armor];
    return tag;
}
