// The progress two co-op players share: items, Metroids, DNA, doors, drained pools and the levels' events.
//
// The game keeps all lasting progress in a store (its "Blackboard"): named values in named sections, an area's (its
// name: which actors are gone, what its scripts have done), GAME, PLAYER_INVENTORY and others; the game object holds
// three, the one in use, the checkpoint's and the save's. Names are kept as hashes (NameHash), and for what was written
// since the save was read also as text. A few times a second the store is compared with what both players have (known),
// and what this game changed goes to the partner, whose game writes it into its own store and, in the same area, does
// what can be seen of it (Effects).
//
// Most values are sent as they are. The ones that count (tanks, DNA, Metroids, an area's percentage) are sent as what was
// added, with the cause: the actor whose flag changed with them (an item), or the Metroid that died last, as the game
// counts one only after its DNA is taken in, seconds later. A cause counts once on each side (counted), whichever game
// saw it first: both players may take the same item, or see the same Metroid die.
//
// Both play one world. Its name (WorldName, a value of the port's own in the store, so it is in the save as well) tells
// whether they do; when they meet (Hello), the one further on in it gives the other all its values, or the host when
// the other plays another world. Samus dying puts the store back to the checkpoint: what both had is written again.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <unordered_map>
#include "coop_game.h"
#include "coop_net.h"

namespace coop {
namespace {

constexpr u32 GameStores = 0x4A8, StoreSize = 0x80;
constexpr u32 StoreSections = 0x04, StoreKeys = 0x08, StoreCount = 0x0C;
constexpr u32 SectionOwner = 0x00, SectionEntries = 0x04, SectionEntryCount = 0x08, EntrySize = 12;   // entries: hash, offset, type
constexpr u32 SectionNames = 0x1C, SectionNameCount = 0x20;   // interned strings: what was written since the save was read
constexpr u32 SectionBuffer = 0x34, SectionData = 0x48, SectionDataSize = 0x4C, SectionChanged = 0x58, OwnerChanged = 0x54;
constexpr u32 TextSize = 0x100;   // a text's room, always

struct Key {
    u32 section, name;
    bool operator<(const Key& o) const { return section != o.section ? section < o.section : name < o.name; }
    bool operator==(const Key& o) const { return section == o.section && name == o.name; }
};
struct Value {
    char type = 0;       // b, i, f, s(tring), c (a block: a map's cells), u (the section's own hash)
    std::string bytes;   // the value: 1, 4, 4 bytes, the text, the block
    bool operator==(const Value& o) const { return type == o.type && bytes == o.bytes; }
    double number() const {
        if (type == 'b') return bytes.empty() ? 0 : bytes[0] != 0;
        if (bytes.size() != 4) return 0;
        if (type == 'i') { s32 v; std::memcpy(&v, bytes.data(), 4); return v; }
        float v; std::memcpy(&v, bytes.data(), 4); return v;
    }
};
using Store = std::map<Key, Value>;

Value Number(char type, double v) {
    Value value{type, std::string(type == 'b' ? 1 : 4, '\0')};
    if (type == 'b') value.bytes[0] = v != 0;
    else if (type == 'i') { const s32 n = static_cast<s32>(std::lround(v)); std::memcpy(value.bytes.data(), &n, 4); }
    else { const float n = static_cast<float>(v); std::memcpy(value.bytes.data(), &n, 4); }
    return value;
}

// ---- names ----
std::unordered_map<u32, std::string> names;   // of the hashes met so far
std::string NameOf(u32 hash) {
    const auto it = names.find(hash);
    if (it != names.end()) return it->second;
    char text[16];
    std::snprintf(text, sizeof text, "#%08x", static_cast<unsigned>(hash));
    return text;
}
void Learn(const std::string& text) { names.emplace(NameHash(text), text); }

const char* const Areas[] = {"s000_surface", "s010_area1", "s020_area2", "s025_area2b", "s028_area2c", "s030_area3",
                             "s033_area3b", "s036_area3c", "s040_area4", "s050_area5", "s060_area6", "s065_area6b",
                             "s067_area6c", "s070_area7", "s090_area9", "s100_area10", "s110_surfaceb"};
const char* const OwnSections[] = {"PLAYER", "Legend", "PlayedCutscenes"};   // each player's own
// Values of GAME that are each player's, or the save file's
const char* const OwnGame[] = {"TotalPlayTime", "Description", "UserID", "Player", "Version", "ModifiedBuildVersionNumber", "HUD",
                               "AMIIBO_MENU_UNLOCKED", "ITEM_RESERVE_TANK_LIFE_FULL", "ITEM_RESERVE_TANK_MISSILE_FULL",
                               "ITEM_RESERVE_TANK_SPECIAL_ENERGY_FULL", "ITEM_RESERVE_TANK_SUPER_MISSILE_FULL"};
const char* const OwnItems[] = {"ITEM_CURRENT_LIFE", "ITEM_CURRENT_SPECIAL_ENERGY", "ITEM_WEAPON_MISSILE_CURRENT",
                                "ITEM_WEAPON_SUPER_MISSILE_CURRENT", "ITEM_WEAPON_POWER_BOMB_CURRENT", "ITEM_METROID_TOTAL_COUNT"};
const char* const Items[] = {"ITEM_ADN", "ITEM_HIGH_JUMP_BOOTS", "ITEM_MAX_LIFE", "ITEM_MAX_SPECIAL_ENERGY", "ITEM_METROID_COUNT",
                             "ITEM_MORPH_BALL", "ITEM_SCREW_ATTACK", "ITEM_SPACE_JUMP", "ITEM_SPIDER_BALL", "ITEM_SPRING_BALL",
                             "ITEM_SPECIAL_ENERGY_SCANNING_PULSE", "ITEM_SPECIAL_ENERGY_ENERGY_SHIELD", "ITEM_SPECIAL_ENERGY_ENERGY_WAVE",
                             "ITEM_SPECIAL_ENERGY_PHASE_DISPLACEMENT", "ITEM_VARIA_SUIT", "ITEM_GRAVITY_SUIT", "ITEM_WEAPON_BOMB",
                             "ITEM_WEAPON_CHARGE_BEAM", "ITEM_WEAPON_GRAPPLE_BEAM", "ITEM_WEAPON_ICE_BEAM", "ITEM_WEAPON_MISSILE_MAX",
                             "ITEM_WEAPON_PLASMA_BEAM", "ITEM_WEAPON_POWER_BOMB_MAX", "ITEM_WEAPON_SPAZER_BEAM",
                             "ITEM_WEAPON_SUPER_MISSILE_MAX", "ITEM_WEAPON_WAVE_BEAM", "ITEM_BABY_HATCHLING"};
const char* const WorldName = "COOP_WORLD";   // in GAME

struct Sections {
    u32 game = NameHash("GAME"), inventory = NameHash("PLAYER_INVENTORY"), progress = NameHash("GAME_PROGRESS");
    u32 defeated = NameHash("DEFEATED_ENEMIES"), stations = NameHash("teleport_locations"), world = NameHash(WorldName);
    u32 count = NameHash("ITEM_METROID_COUNT"), dna = NameHash("ITEM_ADN");
    std::set<u32> areas, own_game, own_items, percent;
};
const Sections& Known() {
    static const Sections s = [] {
        Sections k;
        for (const char* n : Areas) { Learn(n); k.areas.insert(NameHash(n)); Learn(std::string(n) + "_PROGRESS"); k.percent.insert(NameHash(std::string(n) + "_PROGRESS")); }
        for (const char* n : OwnSections) Learn(n);
        for (const char* n : OwnGame) { Learn(n); k.own_game.insert(NameHash(n)); }
        for (const char* n : OwnItems) { Learn(n); k.own_items.insert(NameHash(n)); }
        for (const char* n : Items) Learn(n);
        for (const char* n : {"GAME", "PLAYER_INVENTORY", "GAME_PROGRESS", "DEFEATED_ENEMIES", "teleport_locations", WorldName}) Learn(n);
        return k;
    }();
    return s;
}

enum class Share { No, Set, Count };
Share How(const Key& key, const Value& value) {
    const Sections& k = Known();
    if (value.type != 'b' && value.type != 'i' && value.type != 'f' && value.type != 's') return Share::No;   // (maps: not yet)
    if (key.section == k.inventory) return k.own_items.count(key.name) ? Share::No : Share::Count;
    if (key.section == k.progress || key.section == k.defeated) return value.type == 'i' ? Share::Count : Share::Set;
    if (key.section == k.game) return k.own_game.count(key.name) ? Share::No : k.percent.count(key.name) ? Share::Count : Share::Set;
    if (key.section == k.stations || k.areas.count(key.section)) return Share::Set;
    return Share::No;
}

// ---- the game's store ----
u32 StoreAt(int which) {
    const u32 game = Valid(GamePointer) ? rd32(GamePointer) : 0;
    const u32 at = game + GameStores + StoreSize * which;
    return game && ValidRange(at, StoreSize) ? at : 0;
}
// Each section: its hash, its address
template <typename Each>
void ForSections(u32 store, Each each) {
    const u32 count = rd32(store + StoreCount), sections = rd32(store + StoreSections), keys = rd32(store + StoreKeys);
    if (count > 256 || !ValidRange(sections, count * 4) || !ValidRange(keys, count * 4)) return;
    for (u32 i = 0; i < count; ++i) {
        const u32 section = rd32(sections + i * 4);
        if (ValidRange(section, SectionChanged + 4)) each(rd32(keys + i * 4), section);
    }
}

Store ReadStore(int which) {
    Store store;
    const u32 from = StoreAt(which);
    if (!from) return store;
    std::vector<u32> offsets;
    ForSections(from, [&](u32 key, u32 section) {
        const u32 entries = rd32(section + SectionEntries), n = rd32(section + SectionEntryCount);
        const u32 data = rd32(section + SectionData), size = rd32(section + SectionDataSize);
        if (n > 4096 || size > 0x100000 || !ValidRange(entries, n * EntrySize) || !ValidRange(data, size)) return;
        offsets.clear();
        for (u32 k = 0; k < n; ++k) offsets.push_back(rd32(entries + k * EntrySize + 4));
        std::sort(offsets.begin(), offsets.end());
        for (u32 k = 0; k < n; ++k) {
            const u32 entry = entries + k * EntrySize, at = rd32(entry + 4);
            Value value;
            value.type = static_cast<char>(rd8(entry + 8));
            if (at >= size) continue;
            const auto next = std::upper_bound(offsets.begin(), offsets.end(), at);   // (a block's size is not kept)
            u32 length = (next == offsets.end() ? size : *next) - at;
            if (value.type == 'b') length = std::min(length, 1u);
            else if (value.type == 'i' || value.type == 'f' || value.type == 'u') length = std::min(length, 4u);
            for (u32 b = 0; b < length; ++b) {
                const char c = static_cast<char>(rd8(data + at + b));
                if (value.type == 's' && !c) break;
                value.bytes += c;
            }
            if (value.type == 'b' && !value.bytes.empty()) value.bytes[0] = value.bytes[0] != 0;
            store[{key, rd32(entry)}] = std::move(value);
        }
    });
    return store;
}
// The names the game kept as text
void LearnNames(int which) {
    const u32 from = StoreAt(which);
    if (!from) return;
    ForSections(from, [](u32, u32 section) {
        const u32 list = rd32(section + SectionNames), n = rd32(section + SectionNameCount);
        if (n > 4096 || !ValidRange(list, n * 4)) return;
        for (u32 i = 0; i < n; ++i) {
            const u32 name = rd32(list + i * 4);
            if (!ValidRange(name, 0x18) || names.count(rd32(name + 0x10))) continue;
            if (const u32 text = rd32(name); Valid(text)) Learn(Text(text, 200));
        }
    });
}

// Writes a value as the game's own setter does (0x22ACE4): over the old one, or as a new entry
void WriteStore(CPU* c, const Key& key, const Value& value) {
    const u32 store = StoreAt(0);
    if (!store) return;
    const u32 section = CallGame(c, StoreSection, {{store, Put(&key.section, 4)}, {}});
    if (!ValidRange(section, SectionChanged + 4)) return;
    std::string bytes = value.bytes;
    if (value.type == 's') bytes.resize(TextSize, '\0');
    if (value.type == 's') bytes[TextSize - 1] = '\0';
    const u32 entries = rd32(section + SectionEntries), n = rd32(section + SectionEntryCount);
    u32 offset = 0, found = 0;
    for (u32 i = 0; i < n && !found; ++i) {
        const u32 entry = entries + i * EntrySize;
        if (rd32(entry) != key.name) continue;
        if (static_cast<char>(rd8(entry + 8)) != value.type) return;   // another kind of value: left alone
        found = entry;
        offset = rd32(entry + 4);
    }
    if (!found) {
        offset = rd32(section + SectionDataSize);
        struct { u32 name, offset; u8 type; } entry{key.name, offset, static_cast<u8>(value.type)};
        CallGame(c, StoreInsert, {{section + SectionEntries, Put(&entry, sizeof entry)}, {}});
    }
    CallGame(c, StoreSeek, {{section + SectionBuffer, offset, 0}, {}});
    CallGame(c, StoreWrite, {{section + SectionBuffer, Put(bytes.data(), static_cast<u32>(bytes.size())), static_cast<u32>(bytes.size()), 1}, {}});
    wr8(section + SectionChanged, 1);
    if (const u32 owner = rd32(section + SectionOwner); Valid(owner)) wr8(owner + OwnerChanged, 1);
}

// ---- messages ----
struct Change {
    bool add = false;        // value is what was added, not what it is
    Key key{};
    Value value;
    std::string name;        // if known
    std::string cause;       // of an addition
};

void PutU32(std::string& out, u32 v) { out.append(reinterpret_cast<const char*>(&v), 4); }
void PutString(std::string& out, const std::string& s) { PutU32(out, static_cast<u32>(s.size())); out += s; }
struct Reader {   // of a message from another computer: never past its end
    const std::string& in;
    std::size_t at = 0;
    bool bad = false;
    u32 U32() { u32 v = 0; if (in.size() - at < 4) { bad = true; return 0; } std::memcpy(&v, in.data() + at, 4); at += 4; return v; }
    u8 U8() { if (at >= in.size()) { bad = true; return 0; } return static_cast<u8>(in[at++]); }
    std::string String(u32 most) { const u32 n = U32(); if (bad || n > most || in.size() - at < n) { bad = true; return {}; } at += n; return in.substr(at - n, n); }
};
void PutChange(std::string& out, const Change& change) {
    out += static_cast<char>(change.add);
    PutU32(out, change.key.section); PutU32(out, change.key.name);
    out += change.value.type;
    PutString(out, change.value.bytes); PutString(out, change.name); PutString(out, change.cause);
}
bool GetChange(Reader& in, Change& change) {
    change.add = in.U8() != 0;
    change.key.section = in.U32(); change.key.name = in.U32();
    change.value.type = static_cast<char>(in.U8());
    change.value.bytes = in.String(TextSize - 1);
    change.name = in.String(200);
    change.cause = in.String(400);
    if (in.bad) return false;
    const char t = change.value.type;
    if (change.value.bytes.size() != (t == 'b' ? 1u : t == 'i' || t == 'f' ? 4u : change.value.bytes.size())) return false;
    if (t == 'f' && !std::isfinite(change.value.number())) return false;
    if (!change.name.empty() && NameHash(change.name) != change.key.name) return false;
    return How(change.key, change.value) != Share::No;   // only what is shared, whatever the other sends
}

// ---- the state of the sharing ----
bool hosting = false, synced = false, fresh = true, saw_menu = false, asking = false;
unsigned partner = 0;          // the one known
Store known;                   // what both have
std::set<std::string> counted; // causes, with the value they counted for
std::string last_death;        // the Metroid group that died last, whoever saw it
double next_look = 0, hello_sent = -1e9;
struct Meeting { bool there = false; std::string world; u32 weight = 0, time = 0; } theirs;

std::string WorldOf(const Store& store) {
    const auto it = store.find({Known().game, Known().world});
    return it == store.end() ? "" : it->second.bytes;
}
double NumberOf(const Store& store, const Key& key) { const auto it = store.find(key); return it == store.end() ? 0 : it->second.number(); }
// How far a store is: what the areas hold that was found, and the Metroids
u32 Weight(const Store& store) {
    double sum = NumberOf(store, {Known().inventory, Known().count}) * 1000;
    for (const auto& [key, value] : store) if (key.section == Known().progress && value.type == 'i') sum += value.number() * 1000;
    for (const auto& [key, value] : store) if (Known().areas.count(key.section)) sum += 1;
    return static_cast<u32>(std::clamp(sum, 0.0, 4e9));
}
Store Shared(const Store& store) {
    Store shared;
    for (const auto& [key, value] : store) if (How(key, value) != Share::No) shared.insert({key, value});
    return shared;
}

// ---- what the player gets to see ----
// The item in the player's hands follows: the live inventory writes the store itself
void SetItem(CPU* c, const std::string& item, double value) {
    char number[40];
    std::snprintf(number, sizeof number, "%.6g", value);
    const std::string result = Lua(c, "Game.SetItemAmount(Game.GetPlayerName(), " + Quoted(item) + ", " + number + ")");   // (the Morph Ball is another actor)
    if (result.rfind("error", 0) == 0) std::fprintf(stderr, "coop: %s not set: %s\n", item.c_str(), result.c_str());
}
void AddItem(CPU* c, const std::string& item, double more) {
    const Store now = ReadStore(0);
    const auto amount = [&](const char* name) { return NumberOf(now, {Known().inventory, NameHash(name)}); };
    const double next = std::max(0.0, amount(item.c_str()) + more);
    SetItem(c, item, next);
    if (more <= 0) return;
    // a tank comes filled, as from the level
    if (item == "ITEM_WEAPON_MISSILE_MAX") SetItem(c, "ITEM_WEAPON_MISSILE_CURRENT", std::min(next, amount("ITEM_WEAPON_MISSILE_CURRENT") + more));
    else if (item == "ITEM_WEAPON_SUPER_MISSILE_MAX") SetItem(c, "ITEM_WEAPON_SUPER_MISSILE_CURRENT", std::min(next, amount("ITEM_WEAPON_SUPER_MISSILE_CURRENT") + more));
    else if (item == "ITEM_WEAPON_POWER_BOMB_MAX") SetItem(c, "ITEM_WEAPON_POWER_BOMB_CURRENT", std::min(next, amount("ITEM_WEAPON_POWER_BOMB_CURRENT") + more));
    else if (item == "ITEM_MAX_LIFE") SetItem(c, "ITEM_CURRENT_LIFE", next);
    else if (item == "ITEM_MAX_SPECIAL_ENERGY")
        Lua(c, "local e = Game.GetPlayer().SPECIALENERGY e.fMaxEnergy = " + std::to_string(next) + " e.fEnergy = " + std::to_string(next));
}

// In the area both are in: the actor a flag names does what the flag says
void Effects(CPU* c, const std::string& name, const Value& value) {
    if (name.rfind("entity_", 0) != 0) return;
    // a Metroid the partner killed while it is fought here: it dies here too (its group ends by itself then)
    if (name.rfind("entity_SG_", 0) == 0) {
        const bool fought = Lua(c, "return Game.GetBoss() ~= nil") == "true";
        if (fought && name.compare(name.size() - 7, 7, "_deaths") == 0) { FightKillBoss(c); return; }
        if (fought) return;
    }
    const std::size_t end = name.rfind('_');
    if (end <= 7) return;
    const std::string actor = name.substr(7, end - 7), what = name.substr(end + 1);
    const std::string result = Lua(c,
        "local n, what, on = " + Quoted(actor) + ", " + Quoted(what) + ", " + (value.number() != 0 ? "true" : "false") + "\n"
        "local e = Game.GetEntity(n) if e == nil then return 'not here' end\n"
        "local has = function(part) return Game.HasEntityComponent(n, part) end\n"
        "if what == 'deaths' or what == 'dead' then\n"
        "  if not on then return '' end\n"
        "  if has('SPAWNGROUP') then e.SPAWNGROUP:DisableSpawnGroup() pcall(Game.DeleteSpawnGroupEntities, n) return 'group gone' end\n"
        "  if n:find('Shield') or n:find('Blob') or n:find('Plant') then Game.DeleteEntity(n) return 'gone' end\n"
        "  return ''\n"
        "elseif what == 'enabled' then\n"
        "  if has('PICKABLE') then Game.DeleteEntity(n) return 'taken' end\n"
        "  if has('HAZAROUSPOOL') then e.HAZAROUSPOOL:Activate(on)\n"
        "    if not on and CurrentScenario.OnHazarousPoolDrain then CurrentScenario.OnHazarousPoolDrain('') end return 'pool' end\n"
        "  if has('SPAWNGROUP') then if on then e.SPAWNGROUP:EnableSpawnGroup() else e.SPAWNGROUP:DisableSpawnGroup() end return 'group' end\n"
        "  if has('TRIGGER') then if on then Game.EnableTrigger(n) else Game.DisableTrigger(n) end return 'trigger' end\n"
        "end return ''");
    if (!result.empty()) std::fprintf(stderr, "coop: %s = %g here: %s\n", name.c_str(), value.number(), result.c_str());
}

const char* Title(const std::string& item) {
    static const std::pair<const char*, const char*> titles[] = {
        {"ITEM_WEAPON_MISSILE_MAX", "Missile Tank"}, {"ITEM_WEAPON_SUPER_MISSILE_MAX", "Super Missile Tank"},
        {"ITEM_WEAPON_POWER_BOMB_MAX", "Power Bomb Tank"}, {"ITEM_MAX_LIFE", "Energy Tank"}, {"ITEM_MAX_SPECIAL_ENERGY", "Aeion Tank"},
        {"ITEM_MORPH_BALL", "Morph Ball"}, {"ITEM_WEAPON_BOMB", "Bomb"}, {"ITEM_SPIDER_BALL", "Spider Ball"}, {"ITEM_SPRING_BALL", "Spring Ball"},
        {"ITEM_HIGH_JUMP_BOOTS", "High Jump Boots"}, {"ITEM_SPACE_JUMP", "Space Jump"}, {"ITEM_SCREW_ATTACK", "Screw Attack"},
        {"ITEM_VARIA_SUIT", "Varia Suit"}, {"ITEM_GRAVITY_SUIT", "Gravity Suit"}, {"ITEM_WEAPON_CHARGE_BEAM", "Charge Beam"},
        {"ITEM_WEAPON_ICE_BEAM", "Ice Beam"}, {"ITEM_WEAPON_WAVE_BEAM", "Wave Beam"}, {"ITEM_WEAPON_SPAZER_BEAM", "Spazer Beam"},
        {"ITEM_WEAPON_PLASMA_BEAM", "Plasma Beam"}, {"ITEM_WEAPON_GRAPPLE_BEAM", "Grapple Beam"},
        {"ITEM_SPECIAL_ENERGY_SCANNING_PULSE", "Scan Pulse"}, {"ITEM_SPECIAL_ENERGY_ENERGY_SHIELD", "Lightning Armor"},
        {"ITEM_SPECIAL_ENERGY_ENERGY_WAVE", "Beam Burst"}, {"ITEM_SPECIAL_ENERGY_PHASE_DISPLACEMENT", "Phase Drift"},
        {"ITEM_METROID_COUNT", "A Metroid defeated"}};
    for (const auto& [key, title] : titles) if (item == key) return title;
    return nullptr;
}

std::string CauseKey(const std::string& cause, const Key& key, double more) {
    char text[32];
    std::snprintf(text, sizeof text, "|%08x%08x%c", static_cast<unsigned>(key.section), static_cast<unsigned>(key.name), more < 0 ? '-' : '+');
    return cause + text;
}
bool IsDeath(const std::string& name) { return name.rfind("entity_SG_", 0) == 0 && name.size() > 7 && name.compare(name.size() - 7, 7, "_deaths") == 0; }

// ---- from this game to the partner ----
// Samus died, and the game went back to its checkpoint: an area knows less than before, or less was found
bool WentBack(const Store& now) {
    for (const auto& [key, value] : known) {
        const auto it = now.find(key);
        if (it == now.end()) return true;
        if (key.section == Known().progress && it->second.number() < value.number()) return true;
    }
    return false;
}

void ApplyAll(CPU* c, const Store& world, const std::string& area, const char* why) {
    const Store now = Shared(ReadStore(0));
    int changed = 0;
    for (const auto& [key, value] : world) {
        const auto it = now.find(key);
        if (it != now.end() && it->second == value) continue;
        ++changed;
        const std::string name = NameOf(key.name);
        if (key.section == Known().inventory && name[0] != '#') {
            AddItem(c, name, value.number() - (it == now.end() ? 0 : it->second.number()));
            continue;
        }
        WriteStore(c, key, value);
        if (key.section == NameHash(area) && name[0] != '#') Effects(c, name, value);
        if (k_abandoned()) return;
    }
    std::fprintf(stderr, "coop: %s: %d of %zu values written\n", why, changed, world.size());
}

void LookForChanges(CPU* c, const std::string& area) {
    Store now = Shared(ReadStore(0));
    if (now.empty()) return;
    if (WentBack(now)) {
        ApplyAll(c, known, area, "back at a checkpoint, the progress of both put back");
        known = Shared(ReadStore(0));
        return;
    }
    std::vector<Change> news;
    bool names_read = false;
    std::string cause;
    for (const auto& [key, value] : now) {
        const auto it = known.find(key);
        if (it != known.end() && it->second == value) continue;
        if (!names_read) { LearnNames(0); names_read = true; }
        Change change;
        change.key = key;
        change.value = value;
        change.name = NameOf(key.name);
        if (change.name[0] == '#') change.name.clear();
        change.add = How(key, value) == Share::Count;
        if (change.add) change.value = Number(value.type, value.number() - (it == known.end() ? 0 : it->second.number()));
        else if (Known().areas.count(key.section) && !change.name.empty()) {
            const std::string actor = NameOf(key.section) + "/" + change.name;
            if (cause.empty() || IsDeath(change.name)) cause = actor;
            if (IsDeath(change.name)) last_death = actor;
        }
        news.push_back(change);
    }
    if (news.empty()) return;
    std::string message(1, static_cast<char>(NewsMessage));
    std::string body;
    u32 count = 0;
    for (Change& change : news) {
        if (change.add) {
            const double more = change.value.number();
            // the game counts a Metroid and takes its DNA seconds after its death
            const bool metroid = more > 0 && (change.key == Key{Known().inventory, Known().count} || change.key == Key{Known().inventory, Known().dna} || change.key.section == Known().defeated);
            change.cause = metroid ? last_death : cause;
            if (!change.cause.empty() && !counted.insert(CauseKey(change.cause, change.key, more)).second) {
                // the partner's game had counted it already: once is enough
                std::fprintf(stderr, "coop: %s %+g here, counted before (%s): taken back\n", NameOf(change.key.name).c_str(), more, change.cause.c_str());
                if (change.key.section == Known().inventory) AddItem(c, NameOf(change.key.name), -more);
                else WriteStore(c, change.key, Number(change.value.type, NumberOf(now, change.key) - more));
                continue;
            }
        }
        std::fprintf(stderr, "coop: to the partner: %s.%s %s%s%s%s\n", NameOf(change.key.section).c_str(), NameOf(change.key.name).c_str(), change.add ? "+" : "= ",
                     change.value.type == 's' ? change.value.bytes.c_str() : std::to_string(change.value.number()).c_str(), change.cause.empty() ? "" : " for ", change.cause.c_str());
        PutChange(body, change);
        ++count;
    }
    if (count) {
        PutU32(message, count);
        coop_net_say(message + body);
    }
    known = Shared(ReadStore(0));
}

// ---- from the partner ----
void TakeNews(CPU* c, Reader& in, const std::string& area) {
    const u32 count = in.U32();
    for (u32 i = 0; i < count && !in.bad; ++i) {
        Change change;
        if (!GetChange(in, change)) { std::fprintf(stderr, "coop: the partner sent something this version does not know: left out\n"); if (in.bad) return; continue; }
        if (!change.name.empty()) Learn(change.name);
        const std::string name = NameOf(change.key.name);
        std::fprintf(stderr, "coop: from the partner: %s.%s %s%s%s%s\n", NameOf(change.key.section).c_str(), name.c_str(), change.add ? "+" : "= ",
                     change.value.type == 's' ? change.value.bytes.c_str() : std::to_string(change.value.number()).c_str(), change.cause.empty() ? "" : " for ", change.cause.c_str());
        if (!change.add) {
            if (Known().areas.count(change.key.section) && IsDeath(name)) last_death = NameOf(change.key.section) + "/" + name;
            WriteStore(c, change.key, change.value);
            if (change.key.section == NameHash(area)) Effects(c, name, change.value);
        } else {
            const double more = change.value.number();
            if (!change.cause.empty() && !counted.insert(CauseKey(change.cause, change.key, more)).second) continue;   // this game counted it
            if (change.key.section == Known().inventory && name[0] != '#') {
                AddItem(c, name, more);
                if (const char* title = more > 0 ? Title(name) : nullptr) Note(std::string(title) + (name == "ITEM_METROID_COUNT" ? " by your partner" : " from your partner"));
            } else WriteStore(c, change.key, Number(change.value.type, NumberOf(ReadStore(0), change.key) + more));
        }
        if (k_abandoned()) return;
    }
}

void SendHello(bool answer) {
    const Store store = ReadStore(0);
    std::string message(1, static_cast<char>(HelloMessage));
    message += static_cast<char>(answer);
    PutString(message, WorldOf(store));
    PutU32(message, Weight(store));
    coop_net_say(message);
    hello_sent = Now();
}

// Both have said where they are: one gives the other its world
void Meet(CPU* c) {
    Store store = ReadStore(0);
    std::string world = WorldOf(store);
    const u32 weight = Weight(store);
    const bool same = !world.empty() && world == theirs.world;
    const bool giving = same && weight != theirs.weight ? weight > theirs.weight : hosting;
    std::fprintf(stderr, "coop: %s; this player's is %u far, the partner's %u: %s\n", same ? "both play one world" : "the partner plays another world",
                 weight, theirs.weight, giving ? "the partner gets this one" : "waiting for the partner's");
    synced = false;
    if (!giving) return;
    if (world.empty()) {
        std::random_device random;
        char text[24];
        std::snprintf(text, sizeof text, "%08x%08x", random(), random());
        WriteStore(c, {Known().game, Known().world}, {'s', text});
        store = ReadStore(0);
    }
    LearnNames(0);
    known = Shared(store);
    if (coop_net_local()) {   // player 2 on this computer has no save of their own: the maps too, as far as player 1 knows them
        std::string maps(1, static_cast<char>(MapsMessage));
        for (const auto& [key, value] : store) {
            if (value.type != 'c' || !Known().areas.count(key.section)) continue;
            PutU32(maps, key.section); PutU32(maps, key.name); PutString(maps, value.bytes);
        }
        coop_net_say(maps);
    }
    std::string message(1, static_cast<char>(WorldMessage));
    PutU32(message, static_cast<u32>(known.size()));
    for (const auto& [key, value] : known) {
        const std::string name = NameOf(key.name);
        PutChange(message, {false, key, value, name[0] == '#' ? "" : name, ""});
    }
    // where its checkpoint is: a partner from another world starts there
    const u32 mine = NameHash("PLAYER");
    const auto text = [&](const char* name) {
        const auto it = store.find({mine, NameHash(name)});
        return it == store.end() ? std::string() : it->second.bytes;
    };
    PutString(message, same ? "" : text("ScenarioID"));
    PutString(message, text("StartPoint"));
    coop_net_say(message);
    counted.clear();
    synced = true;
    Note("your partner joined your game");
}

// (before the world: the level loaded after that shows them)
void TakeMaps(CPU* c, Reader& in) {
    if (!coop_net_local()) return;
    const Store store = ReadStore(0);
    int taken = 0;
    while (!in.bad && in.at < in.in.size()) {
        Key key{};
        key.section = in.U32(); key.name = in.U32();
        const std::string bytes = in.String(0x4000);
        const auto it = in.bad ? store.end() : store.find(key);
        if (in.bad || bytes.empty() || (it != store.end() && (it->second.type != 'c' || it->second.bytes.size() != bytes.size()))) continue;
        WriteStore(c, key, {'c', bytes});
        ++taken;
    }
    const u32 game = Valid(GamePointer) ? rd32(GamePointer) : 0, handle = Valid(game + GameHud) ? rd32(game + GameHud) : 0;
    const u32 hud = Valid(handle + 8) ? rd32(handle + 8) : 0;
    const u32 minimap = Valid(hud) && u32{MinimapOf} && u32{MapsRead} ? CallGame(c, MinimapOf, {{hud}, {}}) : 0;
    if (Valid(minimap)) CallGame(c, MapsRead, {{minimap, StoreAt(0)}, {}});
    std::fprintf(stderr, "coop: player 1's maps: %d taken%s\n", taken, Valid(minimap) ? "" : ", no minimap to show them");
}

void TakeWorld(CPU* c, Reader& in, const std::string& area) {
    const u32 count = in.U32();
    Store world;
    for (u32 i = 0; i < count && !in.bad; ++i) {
        Change change;
        if (!GetChange(in, change)) continue;
        if (!change.name.empty()) Learn(change.name);
        world[change.key] = change.value;
    }
    if (in.bad || world.empty()) { std::fprintf(stderr, "coop: the partner's world did not arrive whole\n"); return; }
    ApplyAll(c, world, area, "the partner's world");
    known = Shared(ReadStore(0));
    counted.clear();
    synced = true;
    Note("you joined your partner's game");
    const std::string there = in.String(64), start = in.String(100);
    if (in.bad || there.empty() || start.empty() || !Known().areas.count(NameHash(there))) return;
    std::fprintf(stderr, "coop: to the partner's checkpoint, %s in %s\n", start.c_str(), there.c_str());
    const std::string result = Lua(c, "Game.LoadScenario('c10_samus', " + Quoted(there) + ", " + Quoted(start) + ", 'samus', 1)");
    if (result.rfind("error", 0) == 0) std::fprintf(stderr, "coop: %s\n", result.c_str());
}

}   // namespace

void ProgressStart(bool host) { hosting = host; Known(); }

void ProgressReset() { fresh = true; synced = false; }
bool ProgressSynced() { return synced; }

bool ProgressCheckpoint(std::string& area, std::string& start) {
    const Store store = ReadStore(0);
    const u32 mine = NameHash("PLAYER");
    const auto text = [&](const char* name) {
        const auto it = store.find({mine, NameHash(name)});
        return it == store.end() ? std::string() : it->second.bytes.substr(0, it->second.bytes.find('\0'));
    };
    area = text("ScenarioID");
    start = text("StartPoint");
    return !area.empty() && !start.empty();
}

bool ProgressTick(CPU* c, const std::string& area, bool playing) {
    if (!coop_net_linked()) return false;
    if (const unsigned now = coop_net_partner(); now != partner) {   // another partner, or its game started anew
        partner = now;
        fresh = true;
        synced = false;
        theirs = {};
        counted.clear();
    }
    if (area == "s010_cockpit") saw_menu = true;   // the title menus: another save may be opened
    if (!playing || area.empty() || area == "s010_cockpit" || !Known().areas.count(NameHash(area))) return false;
    if (saw_menu) { saw_menu = false; fresh = true; synced = false; }
    if (fresh) { fresh = false; asking = true; SendHello(false); }
    // this game's changes go out before the partner's come in: what is theirs is not sent back
    if (synced && Now() >= next_look) { next_look = Now() + .1; LookForChanges(c, area); }
    return true;
}

void ProgressMessage(CPU* c, const std::string& message, const std::string& area) {
        Reader in{message};
        switch (in.U8()) {
        case HelloMessage: {
            const bool answer = in.U8() != 0;
            theirs.world = in.String(64);
            theirs.weight = in.U32();
            if (in.bad) break;
            theirs.there = true;
            if (synced) LookForChanges(c, area);
            if (!answer) SendHello(true);
            else if (!asking) break;   // (both asked at once: they have met)
            asking = false;
            Meet(c);
            break;
        }
        case WorldMessage: TakeWorld(c, in, area); break;
        case MapsMessage: TakeMaps(c, in); break;
        case NewsMessage:
            if (!synced) break;   // (its world comes first)
            LookForChanges(c, area);
            TakeNews(c, in, area);
            known = Shared(ReadStore(0));
            break;
        default: break;
        }
}

std::string StoreText(int which) {
    std::string out;
    char text[48];
    for (const auto& [key, value] : ReadStore(which)) {
        std::snprintf(text, sizeof text, "%s%08x %08x %c ", out.empty() ? "" : "\t", static_cast<unsigned>(key.section), static_cast<unsigned>(key.name), value.type);
        out += text;
        if (value.type == 's') out += value.bytes;
        else for (const char b : value.bytes) { std::snprintf(text, sizeof text, "%02x", static_cast<u8>(b)); out += text; }
    }
    return out;
}

}   // namespace coop
