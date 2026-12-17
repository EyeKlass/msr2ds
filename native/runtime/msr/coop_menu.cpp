// The CO-OP page behind the scenes (coop_menu.h). The host's game shows the join code; the one who joins types it in the
// launcher, which links to the host's game, gets its save and starts the game on it, in a folder of its own
// (user/coop-save, one earlier copy kept beside it): the player's own saves are never touched. The game then links again
// (the environment's MSR_COOP: host or join, MSR_COOP_CODE, _SERVER, _ADDRESS).
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <utility>
#include <vector>
#include "coop_crypto.h"
#include "coop_menu.h"

#ifndef MSR_COOP_SERVER
#define MSR_COOP_SERVER ""
#endif

namespace fs = std::filesystem;
namespace {

std::mutex lock;
fs::path user;
bool in_game = false, fetching = false, start = false, changed = true, note_bad = false;
CoopLink link;           // being hosted or joined; no code: none
std::string server, note, last_status;
double asked = -1e9;

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
fs::path Path(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }
std::string Text(const fs::path& path) { const std::u8string s = path.u8string(); return std::string(s.begin(), s.end()); }
std::string Trim(std::string s) {
    while (!s.empty() && std::strchr(" \t\r\n", s.back())) s.pop_back();
    while (!s.empty() && std::strchr(" \t\r\n", s.front())) s.erase(0, 1);
    return s;
}
void SetEnv(const char* name, const std::string& value) {   // empty: removed
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    if (value.empty()) unsetenv(name); else setenv(name, value.c_str(), 1);
#endif
}
std::string Env(const char* name) { const char* v = std::getenv(name); return v ? v : ""; }

void PutU32(std::string& out, std::uint32_t v) { out.append(reinterpret_cast<const char*>(&v), 4); }
bool GetU32(const std::string& in, std::size_t& at, std::uint32_t& v) {
    if (in.size() < at || in.size() - at < 4) return false;
    std::memcpy(&v, in.data() + at, 4);
    at += 4;
    return true;
}
// A path inside the save folder and nothing else: it comes from another computer
bool Safe(const std::string& path) {
    if (path.empty() || path.size() > 120) return false;
    std::size_t from = 0;
    int parts = 0;
    while (from <= path.size()) {
        const std::size_t end = std::min(path.find('/', from), path.size());
        const std::string part = path.substr(from, end - from);
        if (part.empty() || part.front() == '.' || part.back() == '.' || ++parts > 4) return false;
        for (const char c : part)
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-' && c != '.') return false;
        from = end + 1;
    }
    return true;
}

}   // namespace

std::string coop_pack_save() {
    const std::string dir = Env("PWR_SAVE_DIR");
    const fs::path root = (dir.empty() ? user / "native-save" : Path(dir)) / "savedata";
    std::string body;
    std::uint32_t count = 0, file = 0;
    fs::file_time_type newest{};
    std::error_code e;
    for (fs::recursive_directory_iterator it(root, e), end; !e && it != end && count < 256; it.increment(e)) {
        if (!it->is_regular_file(e)) continue;
        const std::u8string relative = fs::relative(it->path(), root, e).generic_u8string();
        const std::string name(relative.begin(), relative.end());
        std::ifstream in(it->path(), std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), {});
        if (!Safe(name) || bytes.size() > (4u << 20) || body.size() > (6u << 20)) continue;
        PutU32(body, static_cast<std::uint32_t>(name.size())); body += name;
        PutU32(body, static_cast<std::uint32_t>(bytes.size())); body += bytes;
        ++count;
        // profile0/samus.bmssv: a save file's progress; the one written last is the one played
        if (name.rfind("profile", 0) == 0 && name.size() > 9 && name.find("samus") != std::string::npos && it->last_write_time(e) >= newest) {
            newest = it->last_write_time(e);
            file = static_cast<std::uint32_t>(name[7] - '0') + 1;
        }
    }
    std::string message(1, static_cast<char>(SaveFiles));
    PutU32(message, file); PutU32(message, count);
    return message + body;
}

bool coop_unpack_save(const std::string& message, const std::string& folder, int& file, std::string& why) {
    std::size_t at = 1;
    std::uint32_t played = 0, count = 0;
    std::vector<std::pair<std::string, std::string>> files;
    bool whole = GetU32(message, at, played) && GetU32(message, at, count) && count <= 256 && played <= 9;
    for (std::uint32_t i = 0; whole && i < count; ++i) {
        std::uint32_t n = 0;
        whole = GetU32(message, at, n) && n <= 120 && message.size() - at >= n;
        if (!whole) break;
        std::string name = message.substr(at, n);
        at += n;
        whole = GetU32(message, at, n) && message.size() - at >= n && Safe(name);
        if (!whole) break;
        files.emplace_back(std::move(name), message.substr(at, n));
        at += n;
    }
    if (!whole || at != message.size()) { why = "Your partner's save did not arrive whole."; return false; }
    if (files.empty()) { why = "Your partner has no save yet: they need to start a file first."; return false; }
    const fs::path root = Path(folder), fresh = root / "savedata.new", here = root / "savedata", before = root / "savedata.before";
    std::error_code e;
    fs::remove_all(fresh, e);
    for (const auto& [name, bytes] : files) {
        const fs::path to = fresh / Path(name);
        fs::create_directories(to.parent_path(), e);
        std::ofstream out(to, std::ios::binary);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!out.flush()) { why = "Your partner's save could not be written in " + folder + "."; return false; }
    }
    if (fs::exists(here, e)) { fs::remove_all(before, e); fs::rename(here, before, e); }
    fs::rename(fresh, here, e);
    if (e) { why = "Your partner's save could not be put in place (" + e.message() + ")."; return false; }
    file = static_cast<int>(played);
    return true;
}

void coop_menu_start(const std::string& user_folder, bool game) {
    const std::lock_guard<std::mutex> guard(lock);
    user = Path(user_folder);
    in_game = game;
    server = MSR_COOP_SERVER;
    std::ifstream in(user / "msr" / "coop-server.txt");
    if (in) std::getline(in, server);
    server = Trim(server);
    if (game && !Env("MSR_COOP").empty()) {   // started by the launcher for it: the game opens the link itself (coop.cpp)
        link.host = Env("MSR_COOP") == "host";
        link.code = Env("MSR_COOP_CODE");
        link.server = Env("MSR_COOP_SERVER");
        link.address = Env("MSR_COOP_ADDRESS");
        const std::string file = Env("MSR_COOP_FILE");
        if (!link.host && !file.empty()) note = "Open file " + file + " in the file select: the one your partner plays.";
    }
    changed = true;
}

bool coop_menu_changed() {
    const std::string status = coop_net_status();
    const std::lock_guard<std::mutex> guard(lock);
    if (status != last_status) { last_status = status; changed = true; }
    return changed;
}

CoopView coop_menu_view() {
    CoopView view;
    view.linked = coop_net_linked();
    view.available = !in_game || coop_game_available();
    const std::lock_guard<std::mutex> guard(lock);
    changed = false;
    view.on = !link.code.empty();
    view.hosting = link.host;
    view.fetching = fetching;
    view.code = link.code;
    view.status = view.on ? last_status : "";
    view.note = note;
    view.note_bad = note_bad;
    view.server = server;
    return view;
}

void coop_menu_host() {
    CoopLink opened;
    {
        const std::lock_guard<std::mutex> guard(lock);
        link = CoopLink{};
        link.host = true;
        link.code = coop_code_clean(Env("PWR_COOP_CODE"));   // (tests: a code known beforehand)
        if (link.code.empty()) link.code = coop_code_new();
        link.port = CoopPort;
        link.server = server;
        note_bad = false;
        note = server.empty() ? "No connection server is set: your partner types the code, then @ and your address (for example " + link.code +
                                    "@203.0.113.5), and UDP port " + std::to_string(CoopPort) + " has to be open to them."
                              : "";
        changed = true;
        if (!in_game) { start = true; return; }
        opened = link;
    }
    coop_game_open(opened);
}

void coop_menu_join(const std::string& typed) {
    CoopLink opened;
    {
        const std::lock_guard<std::mutex> guard(lock);
        if (in_game) return;
        std::string code = Trim(typed), address;
        if (const std::size_t at = code.find('@'); at != std::string::npos) { address = Trim(code.substr(at + 1)); code.resize(at); }
        changed = true;
        note_bad = true;
        link = CoopLink{};
        link.code = coop_code_clean(code);
        if (link.code.empty()) { note = "That is not a join code: it has twelve letters and digits, like ABCD-EFGH-JKMN."; return; }
        link.server = address.empty() ? server : "";
        link.address = address;
        if (link.server.empty() && address.empty()) {
            link = CoopLink{};
            note = "No connection server is set: type the code, then @ and your partner's address.";
            return;
        }
        note_bad = false;
        note.clear();
        fetching = true;
        asked = -1e9;
        opened = link;
    }
    if (!coop_net_open(opened)) {
        const std::lock_guard<std::mutex> guard(lock);
        link = CoopLink{};
        fetching = false;
        note = "The link could not be opened (see the log).";
        note_bad = changed = true;
    }
}

void coop_menu_stop() {
    bool game;
    {
        const std::lock_guard<std::mutex> guard(lock);
        link = CoopLink{};
        fetching = start = false;
        note.clear();
        changed = true;
        game = in_game;
    }
    if (game) coop_game_stop();
    else coop_net_close();
}

void coop_menu_server(const std::string& address) {
    const std::lock_guard<std::mutex> guard(lock);
    server = Trim(address);
    changed = true;
    std::error_code e;
    fs::create_directories(user / "msr", e);
    std::ofstream(user / "msr" / "coop-server.txt") << server << "\n";
}

bool coop_menu_tick() {
    static bool first = true;
    if (first) {   // PWR_COOP_AUTO=host, or join:<code> (tests): as if chosen on the page
        first = false;
        const std::string what = Env("PWR_COOP_AUTO");
        if (what == "host") coop_menu_host();
        if (what.rfind("join:", 0) == 0) coop_menu_join(what.substr(5));
    }
    bool fetch;
    {
        const std::lock_guard<std::mutex> guard(lock);
        fetch = fetching;
    }
    if (fetch && coop_net_linked()) {
        if (Now() - asked > 8) { asked = Now(); coop_net_say(std::string(1, static_cast<char>(SaveRequest))); }
        std::string message;
        while (coop_net_hear(message, true)) {
            if (message.empty() || static_cast<unsigned char>(message[0]) != SaveFiles) continue;
            coop_net_close();   // (the game links again)
            const std::lock_guard<std::mutex> guard(lock);
            const std::string folder = Text(user / "coop-save");
            int file = 0;
            std::string why;
            fetching = false;
            changed = true;
            if (!coop_unpack_save(message, folder, file, why)) {
                link = CoopLink{};
                note = why;
                note_bad = true;
                break;
            }
            std::fprintf(stderr, "coop: the partner's save is in user/coop-save; they play file %d\n", file);
            SetEnv("PWR_SAVE_DIR", folder);
            SetEnv("RECOMP_SAVES_OFF", "1");   // (save sync is for the player's own saves)
            SetEnv("MSR_COOP_FILE", file ? std::to_string(file) : "");
            start = true;
            break;
        }
    }
    const std::lock_guard<std::mutex> guard(lock);
    if (!start) return false;
    start = false;
    SetEnv("MSR_COOP", link.host ? "host" : "join");
    SetEnv("MSR_COOP_CODE", link.code);
    SetEnv("MSR_COOP_SERVER", link.server);
    SetEnv("MSR_COOP_ADDRESS", link.address);
    return true;
}

void coop_menu_started() {
    for (const char* name : {"MSR_COOP", "MSR_COOP_CODE", "MSR_COOP_SERVER", "MSR_COOP_ADDRESS", "MSR_COOP_FILE"}) SetEnv(name, "");
    const std::lock_guard<std::mutex> guard(lock);
    if (!link.host) { SetEnv("PWR_SAVE_DIR", ""); SetEnv("RECOMP_SAVES_OFF", ""); }
    link = CoopLink{};
    note.clear();
    changed = true;
}
