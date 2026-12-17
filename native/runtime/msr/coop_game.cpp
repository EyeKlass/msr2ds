// The co-op's way into the game (coop_game.h).
#include <chrono>
#include <cstdio>
#include "msr.h"
#include "coop_game.h"

namespace coop {

constexpr u32 LuaGlobals = 0xFFFFD8EE;       // LUA_GLOBALSINDEX

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Guest memory of the port's own, past the threads' TLS blocks: text and small structures passed to the game
constexpr u32 Scratch = 0x1FFA0000, ScratchSize = 0x10000;
u32 scratch_at = 0;

u32 Put(const void* data, u32 size) {
    const u32 need = (size + 7) & ~7u;
    if (need > ScratchSize) return 0;
    if (scratch_at + need > ScratchSize) scratch_at = 0;
    const u32 at = Scratch + scratch_at;
    scratch_at += need;
    for (u32 i = 0; i < size; ++i) wr8(at + i, static_cast<const u8*>(data)[i]);
    return at;
}
u32 PutText(const std::string& text) { return Put(text.c_str(), static_cast<u32>(text.size()) + 1); }

bool Valid(u32 address) { return address >= 0x00100000 && k_region_state(address) != 0; }
std::string Text(u32 at, u32 limit) {
    std::string text;
    for (u32 i = 0; i < limit && at; ++i) {
        const char c = static_cast<char>(rd8(at + i));
        if (!c) break;
        text += c;
    }
    return text;
}

// A function of the game called from the hook; its r0. The caller's registers are put back after it.
u32 CallGame(CPU* c, u32 function, const Args& args) {
    const CPU saved = *c;
    u32 sp = (c->r[13] - 0x80) & ~7u;
    const u32 extra = args.r.size() > 4 ? static_cast<u32>(args.r.size()) - 4 : 0;
    sp = (sp - extra * 4) & ~7u;
    for (u32 i = 0; i < args.r.size(); ++i) {
        if (i < 4) c->r[i] = args.r[i];
        else wr32(sp + (i - 4) * 4, args.r[i]);
    }
    for (std::size_t i = 0; i < args.s.size() && i < 16; ++i) std::memcpy(&c->s[i], &args.s[i], 4);
    c->r[13] = sp;
    c->r[14] = EXIT_MAGIC;
    c->r[15] = function & ~1u;
    c->thumb = function & 1;
    rt_run(c);
    const u32 result = c->r[0];
    *c = saved;
    return result;
}

u32 Name(CPU* c, const std::string& text, u32* slot) {
    const u32 zero = 0, at = Put(&zero, 4);
    CallGame(c, MakeName, {{at, PutText(text)}, {}});
    if (slot) *slot = at;
    return rd32(at);
}

// Runs Lua in the game's state; its value as text
std::string Lua(CPU* c, const std::string& code) {
    const u32 state = rd32(LuaStateAt);
    if (!Valid(state)) return "no Lua state";
    const std::string wrapped = "local f, e = loadstring([==[" + code + "]==])\n"
                                "if f then local ok, r = pcall(f) COOP_OUT = (ok and '' or 'error: ') .. tostring(r)\n"
                                "else COOP_OUT = 'error: ' .. tostring(e) end";
    if (CallGame(c, LuaDoString, {{state, PutText(wrapped)}, {}}) != 0) return "error: did not run";
    CallGame(c, LuaGetField, {{state, LuaGlobals, PutText("COOP_OUT")}, {}});
    const std::string out = Text(CallGame(c, LuaToLString, {{state, 0xFFFFFFFFu, 0}, {}}));
    CallGame(c, LuaSetTop, {{state, 0xFFFFFFFEu}, {}});
    return out;
}
std::string Quoted(const std::string& text) {
    std::string out = "\"";
    char number[8];
    for (const char c : text) {
        if (c >= ' ' && c < 127 && c != '"' && c != '\\' && c != ']') { out += c; continue; }
        std::snprintf(number, sizeof number, "\\%03u", static_cast<unsigned>(static_cast<u8>(c)));
        out += number;
    }
    return out + "\"";
}

float Rf(u32 a) { const u32 w = rd32(a); float f; std::memcpy(&f, &w, 4); return f; }
void Wf(u32 a, float f) { u32 w; std::memcpy(&w, &f, 4); wr32(a, w); }

u32 Held(u32 offset) {   // the actor behind one of the game object's handles
    const u32 game = Valid(GamePointer) ? rd32(GamePointer) : 0;
    const u32 handle = Valid(game + offset) ? rd32(game + offset) : 0;
    return Valid(handle + 8) ? rd32(handle + 8) : 0;
}
u32 LevelLayer() {
    const u32 game = Valid(GamePointer) ? rd32(GamePointer) : 0;
    const u32 layer = Valid(game + GameLayer) ? rd32(game + GameLayer) : 0;
    return Valid(layer + LayerName) ? layer : 0;
}
// The area's name (s010_area1), empty without one
std::string AreaName(u32 layer) {
    const u32 name = layer ? rd32(layer + LayerName) : 0;
    const u32 text = Valid(name) ? rd32(name) : 0;
    return Valid(text) ? Text(text, 64) : "";
}
u32 NameHash(const std::string& text) {
    u32 h = 0xFFFFFFFFu;
    for (const char c : text) {
        h ^= static_cast<u8>(c);
        for (int bit = 0; bit < 8; ++bit) h = h >> 1 ^ (h & 1 ? 0xEDB88320u : 0);
    }
    return h;
}

bool ValidRange(u32 at, u32 size) { return Valid(at) && (size == 0 || Valid(at + size - 1)); }

bool GameFits() {
    for (const GameAddr& at : {FrameLimiter, LuaStateAt, LuaDoString, LuaGetField, LuaToLString, LuaSetTop, MakeName, DropName,
                               GamePointer, ActorPart, PartEnable, FindActor, FindFlags, ActorEnable, SpawnerAt, SpawnActor, SpawnFlags, LayerAdd,
                               SetPosition, SetAngles, ModelVtable, SkeletonUpdate, StoreSection, StoreInsert, StoreSeek, StoreWrite})
        if (!u32{at}) return false;
    // (the first words of two of them: a game mod's code may differ)
    return rd32(SpawnActor) == 0xE92D40F8u && rd32(SkeletonUpdate) == 0xE3A02000u;
}

void Note(const std::string& text) { msr_state_note(("Co-op: " + text).c_str()); }

}   // namespace coop
