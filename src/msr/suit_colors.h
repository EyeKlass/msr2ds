// Copyright 2026 Samus Returns port
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

// The suits whose colors the player can change (the menu's Suit colors page), their parts, the colors the game paints
// them in and the ready-made sets. A color is 0xRRGGBB, or -1 for the game's own. The menu and settings.ini hold them
// (PlayerSettings::suit_colors), Presentation::suit_colors publishes them, and msr-native's suit_colors.cpp puts them
// into the suits' textures.

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace MSR::SuitColors {

enum Suit { Power, Varia, Gravity, FusionPower, FusionVaria, FusionGravity, SuitCount };
enum Part { Armor, Trim, Helmet, Lights, Cannon, PartCount };   ///< Trim: the second armor color of the suits that have one
inline constexpr int ColorCount = int{SuitCount} * int{PartCount};
using Colors = std::array<int, ColorCount>;   ///< [suit * PartCount + part]

inline constexpr std::array<const char*, SuitCount> SuitNames{"Power Suit",  "Varia Suit",        "Gravity Suit",
                                                              "Fusion Suit", "Fusion Varia Suit", "Fusion Gravity Suit"};
/// A part's name in the menu; nullptr: the suit has no such part
inline const char* PartName(int suit, int part) {
    switch (part) {
    case Armor: return suit >= FusionPower ? "Bodysuit" : "Armor";
    case Trim: return suit >= FusionPower ? "Plates" : suit == Gravity ? "Armor, second color" : nullptr;
    case Helmet: return "Helmet";
    case Lights: return "Visor and lights";
    case Cannon: return "Arm cannon";
    default: return nullptr;
    }
}

/// The game's own colors: what its textures have where the light falls on the part
inline constexpr std::array<std::array<int, PartCount>, SuitCount> GameColors{{
    {0xD9B01C, -1, 0xC81E1E, 0x8CFF50, 0x1FA39B},
    {0xC8641E, -1, 0xC81E1E, 0x8CFF50, 0x1FA39B},
    {0x5A4678, 0xC8960F, 0xC81E1E, 0x5AF0FF, 0x1FA39B},
    {0x0F6496, 0xC8A028, 0xC81E1E, 0x50F0FF, 0x1E6E1E},
    {0x00640F, 0xBE5A6E, 0xC81E1E, 0x50F0FF, 0x1E6E1E},
    {0x780082, 0x3CA0BE, 0xC81E1E, 0x50F0FF, 0x1E6E1E},
}};

/// What the menu shows for them: the lights as they glow in the game, over the texture's color
inline int ShownColor(int suit, int part) {
    return part != Lights ? GameColors[suit][part] : suit == Power || suit == Varia ? 0x00FF00 : 0x00FFFF;
}

struct Hsv { float h = 0, s = 0, v = 0; };   ///< Degrees, 0..1, 0..1
inline Hsv ToHsv(float r, float g, float b) {
    const float mx = std::max({r, g, b}), mn = std::min({r, g, b}), c = mx - mn;
    Hsv out{0.f, mx > 0.f ? c / mx : 0.f, mx};
    if (c > 0.f) {
        out.h = 60.f * (mx == r ? (g - b) / c : mx == g ? (b - r) / c + 2.f : (r - g) / c + 4.f);
        if (out.h < 0.f) out.h += 360.f;
    }
    return out;
}
inline Hsv ToHsv(int rgb) { return ToHsv((rgb >> 16 & 255) / 255.f, (rgb >> 8 & 255) / 255.f, (rgb & 255) / 255.f); }
inline void FromHsv(const Hsv& c, float out[3]) {
    const float x = c.h / 60.f;
    const int i = static_cast<int>(x) % 6;
    const float f = x - std::floor(x), p = c.v * (1.f - c.s), q = c.v * (1.f - c.s * f), t = c.v * (1.f - c.s * (1.f - f));
    const float table[6][3] = {{c.v, t, p}, {q, c.v, p}, {p, c.v, t}, {p, q, c.v}, {t, p, c.v}, {c.v, p, q}};
    for (int k = 0; k < 3; ++k) out[k] = table[i][k];
}
inline int ToRgb(const Hsv& c) {
    float v[3];
    FromHsv(c, v);
    int rgb = 0;
    for (const float k : v) rgb = rgb << 8 | static_cast<int>(std::clamp(k, 0.f, 1.f) * 255.f + .5f);
    return rgb;
}

/// Ready-made sets, for any suit
struct Preset { const char* name; std::array<int, PartCount> colors; };
inline constexpr std::array<Preset, 9> Presets{{
    {"The game's colors", {-1, -1, -1, -1, -1}},
    {"Midnight", {0x2A2D34, 0x50555F, 0x16181C, 0xFF3020, 0x3A3E46}},
    {"Arctic", {0xE6EEF2, 0x7FB4D6, 0x3F78B4, 0x40D8FF, 0xC2D2DC}},
    {"Crimson", {0xB01424, 0x3A3A40, 0x2C2C32, 0xFFC030, 0x5A5A62}},
    {"Cobalt", {0x1E50C8, 0xE0E4EA, 0xE0E4EA, 0x40E8FF, 0x2C4A90}},
    {"Emerald", {0x128A4A, 0xD8B040, 0xD8B040, 0xC8FF50, 0x1C5A3C}},
    {"Violet", {0x7A2CC0, 0xE088D8, 0xC83CA0, 0xFFB0FF, 0x4A2C80}},
    {"Phazon", {0x20283C, 0x2060E0, 0x2848A0, 0x30B0FF, 0x1C3CA0}},
    {"Copper", {0xA85A2A, 0x4E6E64, 0x5C3820, 0x80FFD8, 0x4E8070}},
}};

inline constexpr Colors GameOwn() {
    Colors all{};
    for (int& c : all) c = -1;
    return all;
}

/// settings.ini's text: "power-armor:FF8000 gravity-lights:00FF40", what is the game's left out
inline constexpr std::array<const char*, SuitCount> SuitKeys{"power", "varia", "gravity", "fusion", "fusionvaria", "fusiongravity"};
inline constexpr std::array<const char*, PartCount> PartKeys{"armor", "trim", "helmet", "lights", "cannon"};
inline std::string ToText(const Colors& colors) {
    std::string out;
    for (int i = 0; i < ColorCount; ++i) {
        if (colors[i] < 0) continue;
        static constexpr char hex[] = "0123456789ABCDEF";
        if (!out.empty()) out += ' ';
        out += std::string(SuitKeys[i / PartCount]) + '-' + PartKeys[i % PartCount] + ':';
        for (int s = 20; s >= 0; s -= 4) out += hex[colors[i] >> s & 15];
    }
    return out;
}
inline Colors FromText(const std::string& text) {
    Colors out = GameOwn();
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find(' ', at);
        if (end == std::string::npos) end = text.size();
        const std::string entry = text.substr(at, end - at);
        at = end + 1;
        const std::size_t dash = entry.find('-'), colon = entry.find(':');
        if (dash == std::string::npos || colon == std::string::npos || colon < dash || entry.size() != colon + 7) continue;
        const std::string suit = entry.substr(0, dash), part = entry.substr(dash + 1, colon - dash - 1);
        int rgb = 0;
        bool good = true;
        for (std::size_t i = colon + 1; i < entry.size(); ++i) {
            const char ch = entry[i];
            const int digit = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : -1;
            good = good && digit >= 0;
            rgb = rgb << 4 | (digit & 15);
        }
        for (int s = 0; good && s < SuitCount; ++s)
            for (int p = 0; p < PartCount; ++p)
                if (suit == SuitKeys[s] && part == PartKeys[p] && PartName(s, p)) out[s * PartCount + p] = rgb;
    }
    return out;
}

} // namespace MSR::SuitColors
