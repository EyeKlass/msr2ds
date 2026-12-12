// Black outside the room (#122; the Display tab's "Black out other rooms", off by default). A wider view or the zoom
// shows past the edges of the room Samus is in: the far side of its doors, and only the background of the next room,
// since the game draws one room's objects at a time. With the option, what lies outside the room is covered in black
// with a soft edge, over the picture and under the interface.
//
// The room: the game's levels give each one an outline, a polygon in the level's plane (z = 0) its camera keeps the
// view within (a "collision camera", the area's .bmscc). The follow camera (camera_fov.cpp) holds the current one at
// +0x150: its entity, whose shape (+0x74) holds the polygon (+0x44: a vector of points, x, y, flag, 12 bytes each) and
// its bounds (+0x5C). The game's own view reaches some 40 units past the outline, so the black begins beyond that: in
// the 3DS's own view it never shows.
//
// The picture: pica_sw.c draws it (pica_room_fog) with the projection and the view the world's draws were made with, so
// it stands still in the level, for either eye in stereoscopic 3D. It is a grid over the part of the level's plane in
// view, fixed in the level, each corner as dark as its distance to the outline makes it. Through a door the new room
// comes up as the old one goes.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>
#include "msr.h"
#include "common/common_types.h"
#include "msr/presentation.h"
#include "cpu.h"
extern "C" {
#include "kernel.h"
#include "pica_int.h"
}

namespace {

namespace P = MSR::Presentation;

constexpr u32 CameraRoom = 0x150, RoomName = 0x24, RoomShape = 0x74, ShapePolygons = 0x44, ShapeCount = 0x48, ShapeBounds = 0x5C;
constexpr float Margin = 45.f;    // past the outline: what the 3DS's own view shows of it
constexpr float Feather = 170.f;  // from there to black
constexpr float ComeUp = .2f, GoDown = .4f;   // seconds
constexpr std::size_t MaxPoints = 128;          // (the game's levels: 32 at most)

struct Point { float x, y; };
struct Room {
    u32 at = 0, name = 0;
    std::vector<Point> points;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float shown = 0;   // 0 black .. 1 seen
    bool Same(const Room& o) const { return at == o.at && name == o.name && x0 == o.x0 && y0 == o.y0 && x1 == o.x1 && y1 == o.y1; }
};

std::mutex lock;
std::vector<Room> rooms;   // the current one last; the ones before it while they go
bool known = false;        // the last one is the room the camera is in now
double last_s = 0;

bool Valid(u32 address) { return address >= 0x00100000 && !(address & 3) && k_region_state(address) != 0; }
float Rf(u32 a) { const u32 w = rd32(a); float f; std::memcpy(&f, &w, 4); return f; }
double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// The camera's room from the game's memory; false when there is none, or nothing that reads as one.
bool Read(u32 camera, Room& out) {
    if (!Valid(camera + CameraRoom)) return false;
    const u32 room = rd32(camera + CameraRoom);
    if (!Valid(room) || !Valid(room + RoomShape)) return false;
    const u32 shape = rd32(room + RoomShape);
    if (!Valid(shape) || !Valid(shape + ShapeBounds + 12) || rd32(shape + ShapeCount) < 1) return false;
    const u32 list = rd32(shape + ShapePolygons);
    if (!Valid(list) || !Valid(list + 4)) return false;
    const u32 points = rd32(list), n = rd32(list + 4);
    if (n < 3 || n > MaxPoints || !Valid(points) || !Valid(points + n * 12 - 4)) return false;
    out.at = room;
    out.name = rd32(room + RoomName);
    out.x0 = Rf(shape + ShapeBounds); out.y0 = Rf(shape + ShapeBounds + 4);
    out.x1 = Rf(shape + ShapeBounds + 8); out.y1 = Rf(shape + ShapeBounds + 12);
    out.points.resize(n);
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (u32 i = 0; i < n; ++i) {
        const Point p{Rf(points + 12 * i), Rf(points + 12 * i + 4)};
        if (!(std::fabs(p.x) < 1e6f) || !(std::fabs(p.y) < 1e6f)) return false;
        out.points[i] = p;
        x0 = std::min(x0, p.x); y0 = std::min(y0, p.y); x1 = std::max(x1, p.x); y1 = std::max(y1, p.y);
    }
    // its bounds are the points': what says that this is a room's shape and not something else in its place
    return std::fabs(x0 - out.x0) < 1.f && std::fabs(y0 - out.y0) < 1.f && std::fabs(x1 - out.x1) < 1.f && std::fabs(y1 - out.y1) < 1.f;
}

// how far (x, y) is outside the room, 0 inside
float Outside(const Room& r, float x, float y) {
    bool in = false;
    float best = 1e18f;
    const std::size_t n = r.points.size();
    for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
        const Point a = r.points[j], b = r.points[i];
        if ((a.y > y) != (b.y > y) && x < (b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x) in = !in;
        const float ex = b.x - a.x, ey = b.y - a.y, l = ex * ex + ey * ey;
        const float t = l > 0 ? std::clamp(((x - a.x) * ex + (y - a.y) * ey) / l, 0.f, 1.f) : 0.f;
        const float dx = a.x + t * ex - x, dy = a.y + t * ey - y;
        best = std::min(best, dx * dx + dy * dy);
    }
    return in ? 0.f : std::sqrt(best);
}

float Seen(const Room& r, float x, float y) {
    // (far outside its bounds: not seen, without the outline)
    const float bx = std::max({r.x0 - x, x - r.x1, 0.f}), by = std::max({r.y0 - y, y - r.y1, 0.f});
    if (std::max(bx, by) >= Margin + Feather) return 0.f;
    const float t = std::clamp((Outside(r, x, y) - Margin) / Feather, 0.f, 1.f);
    return 1.f - t * t * (3.f - 2.f * t);
}

bool Invert(const double m[9], double o[9]) {
    const double a = m[4] * m[8] - m[5] * m[7], b = m[5] * m[6] - m[3] * m[8], c = m[3] * m[7] - m[4] * m[6];
    const double d = m[0] * a + m[1] * b + m[2] * c;
    if (!(std::fabs(d) > 1e-12)) return false;
    o[0] = a / d; o[1] = (m[2] * m[7] - m[1] * m[8]) / d; o[2] = (m[1] * m[5] - m[2] * m[4]) / d;
    o[3] = b / d; o[4] = (m[0] * m[8] - m[2] * m[6]) / d; o[5] = (m[2] * m[3] - m[0] * m[5]) / d;
    o[6] = c / d; o[7] = (m[1] * m[6] - m[0] * m[7]) / d; o[8] = (m[0] * m[4] - m[1] * m[3]) / d;
    return true;
}

} // namespace

// camera_fov.cpp, each frame of the game on its own thread: the room of the camera in use
void msr_room_note(u32 camera) {
    if (!P::room_fog.load(std::memory_order_relaxed)) {
        std::scoped_lock guard{lock};
        rooms.clear(); known = false;
        return;
    }
    Room now;
    const bool ok = camera && Read(camera, now);
    std::scoped_lock guard{lock};
    known = ok;
    if (!ok || (!rooms.empty() && rooms.back().Same(now))) return;
    const bool first = rooms.empty();
    for (auto it = rooms.begin(); it != rooms.end(); ++it)   // back into the room just left: it comes up from where it is
        if (it->Same(now)) { now.shown = it->shown; rooms.erase(it); break; }
    if (first) now.shown = 1.f;
    rooms.push_back(std::move(now));
    if (rooms.size() > 4) rooms.erase(rooms.begin());
    static const bool trace = std::getenv("PWR_ROOM_TRACE") != nullptr;
    if (trace) {
        const Room& r = rooms.back();
        std::fprintf(stderr, "msr: room %08x at %08x: %u points, %g..%g x %g..%g\n", r.name, r.at, static_cast<unsigned>(r.points.size()),
                     static_cast<double>(r.x0), static_cast<double>(r.x1), static_cast<double>(r.y0), static_cast<double>(r.y1));
    }
}

extern "C" int msr_room_fog_on(void) { return P::room_fog.load(std::memory_order_relaxed) && P::enabled.load(std::memory_order_relaxed) ? 1 : 0; }

// pica_sw.c (the GX thread): the black for a picture whose world was drawn with this projection and view (the vertex
// shader's c0-c3 and c4-c7, rows), scaled by sx, sy in clip space. Triangles into v and idx (room for nv, ni); the
// number of indices, 0 when there is nothing to cover.
extern "C" unsigned msr_room_fog(const float proj[16], const float view[16], float sx, float sy, Vtx* v, unsigned nv, uint32_t* idx,
                                 unsigned ni, unsigned* vertices) {
    *vertices = 0;
    std::scoped_lock guard{lock};
    const double now = Now();
    const float dt = static_cast<float>(std::clamp(now - last_s, 0., .1));
    last_s = now;
    if (rooms.empty() || !known) return 0;
    for (std::size_t i = 0; i < rooms.size(); ++i) {
        Room& r = rooms[i];
        r.shown = i + 1 == rooms.size() ? std::min(r.shown + dt / ComeUp, 1.f) : r.shown - dt / GoDown;
    }
    rooms.erase(std::remove_if(rooms.begin(), rooms.end() - 1, [](const Room& r) { return r.shown <= 0.f; }), rooms.end() - 1);

    // only where the camera looks straight at the level, as in play: a scene's camera, turned, shows what it wants to
    if (std::fabs(view[8]) > .06f || std::fabs(view[9]) > .06f) return 0;
    // the level's plane z = 0 -> clip x, y, w (the columns x, y and 1 of projection * view), and back
    double m[9];
    for (int row = 0; row < 3; ++row) {
        const float* p = proj + 4 * (row == 2 ? 3 : row);
        const double s = row == 0 ? sx : row == 1 ? sy : 1.;
        const int column[3] = {0, 1, 3};
        for (int k = 0; k < 3; ++k) {
            double t = 0;
            for (int j = 0; j < 4; ++j) t += static_cast<double>(p[j]) * view[4 * j + column[k]];
            m[3 * row + k] = t * s;
        }
    }
    double back[9];
    if (!Invert(m, back)) return 0;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int c = 0; c < 4; ++c) {
        const double cx = c & 1 ? 1 : -1, cy = c & 2 ? 1 : -1;
        const double w = back[6] * cx + back[7] * cy + back[8];
        const float X = static_cast<float>((back[0] * cx + back[1] * cy + back[2]) / w), Y = static_cast<float>((back[3] * cx + back[4] * cy + back[5]) / w);
        if (!(m[6] * X + m[7] * Y + m[8] > 1.)) return 0;   // (a corner looks past the plane: a scene's own camera)
        x0 = std::min(x0, X); y0 = std::min(y0, Y); x1 = std::max(x1, X); y1 = std::max(y1, Y);
    }
    if (!(x1 - x0 < 40000.f) || !(y1 - y0 < 40000.f)) return 0;
    const Room& here = rooms.back();
    if (here.shown >= 1.f && Outside(here, (x0 + x1) / 2, (y0 + y1) / 2) > 600.f) return 0;   // (the camera is elsewhere: a scene)

    // the grid's cells: 40 units, larger for a view so wide that they would be too many; fixed in the level
    float cell = 40.f;
    int nx, ny; float gx, gy;
    for (;; cell *= 1.5f) {
        gx = std::floor(x0 / cell) * cell; gy = std::floor(y0 / cell) * cell;
        nx = static_cast<int>(std::ceil((x1 - gx) / cell)) + 1; ny = static_cast<int>(std::ceil((y1 - gy) / cell)) + 1;
        if (static_cast<unsigned>(nx * ny) <= nv && static_cast<unsigned>((nx - 1) * (ny - 1) * 6) <= ni) break;
    }
    static std::vector<float> dark;
    dark.assign(static_cast<std::size_t>(nx * ny), 0.f);
    bool any = false;
    for (int j = 0; j < ny; ++j) for (int i = 0; i < nx; ++i) {
        const float X = gx + cell * static_cast<float>(i), Y = gy + cell * static_cast<float>(j);
        float seen = 0;
        for (auto r = rooms.rbegin(); r != rooms.rend() && seen < 1.f; ++r)
            if (r->shown > seen) seen = std::max(seen, std::min(r->shown, 1.f) * Seen(*r, X, Y));
        dark[static_cast<std::size_t>(j * nx + i)] = 1.f - seen;
        if (seen < .998f) any = true;
    }
    if (!any) return 0;
    for (int j = 0; j < ny; ++j) for (int i = 0; i < nx; ++i) {
        const double X = gx + static_cast<double>(cell) * i, Y = gy + static_cast<double>(cell) * j;
        const double w = m[6] * X + m[7] * Y + m[8];
        Vtx& o = v[j * nx + i];
        o = Vtx{};
        o.pos = {static_cast<float>((m[0] * X + m[1] * Y + m[2]) / w), static_cast<float>((m[3] * X + m[4] * Y + m[5]) / w), -.5f, 1.f};
        o.col = {0.f, 0.f, 0.f, dark[static_cast<std::size_t>(j * nx + i)]};
        o.quat.w = 1.f;
    }
    unsigned n = 0;
    for (int j = 0; j + 1 < ny; ++j) for (int i = 0; i + 1 < nx; ++i) {
        const uint32_t a = static_cast<uint32_t>(j * nx + i), b = a + 1, c = a + static_cast<uint32_t>(nx), d = c + 1;
        if (dark[a] + dark[b] + dark[c] + dark[d] <= .002f) continue;
        // the diagonal between the two corners more alike: round corners stay round
        const bool ad = std::fabs(dark[a] - dark[d]) <= std::fabs(dark[b] - dark[c]);
        const uint32_t t[6] = {a, b, ad ? d : c, ad ? a : b, d, c};
        std::copy(t, t + 6, idx + n);
        n += 6;
    }
    *vertices = static_cast<unsigned>(nx * ny);
    return n;
}
