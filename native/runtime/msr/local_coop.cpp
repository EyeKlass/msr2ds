// Local co-op (../local_coop.h): two players on one computer, in one window.
//
// Every world is one running game: its memory, its threads, its GPU. So player 2 has a game of their own, a second copy
// of this program that player 1's game starts ("--player2=<name>"), and the two are linked as an online pair is
// (coop_net.cpp), only through shared memory: nothing to set up, no internet, no room code. Player 2's game has no
// window. It draws its view as it would draw a window of that size and leaves the finished picture in shared memory;
// player 1's game puts it beside its own (video.c). It opens no controller either: SDL gives a controller's input to
// whoever opens it, and Steam gives it to the window in front, so player 1's game reads them all and passes on what is
// player 2's. There it comes out of a virtual controller of SDL's, so the menus, bindings and button names work as ever.
//
// Player 2 sees no title screen: as soon as player 1 is in play, their game goes from its title into player 1's world
// (coop.cpp), and the window is split once they are there. Player 1's saves are as always; player 2's game has its own
// folder (user/coop-player2: a copy of player 1's saves, for the game's options in them, made anew at each start) and
// its own settings (settings-player2.ini: player 1's, but for the controls and the suit colors).
//
// Who plays with what: player 1 keeps what they started with; the first button on another controller makes it player
// 2's. The CO-OP tab hands them over the other way around, or gives player 2 the keyboard and mouse.
//
// The control block is made by player 1's game, the block of pictures by player 2's (a new one for each size). On
// Windows they are named sections, gone with the last game; on Linux files in /dev/shm and on macOS POSIX shared memory,
// whose names are removed as soon as both games have them.
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <random>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#elif !defined(__ANDROID__)
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#endif
#endif
#include "../local_coop.h"
#include "coop_menu.h"
#include "msr.h"
#include "msr/presentation.h"
#include "msr/suit_colors.h"

extern "C" {
int video_split_possible(void);
void video_split_release(void);
SDL_Window* video_window(void);
int msr_overlay_typing(void);
int video_resolution(void);
int pica_vk_preload_progress(int* built, int* total);
void main_exit(int code);
void main_set_frame_rate(int fps);
}

#ifdef __ANDROID__   // one program at a time there
extern "C" {
int local_role(void) { return LOCAL_NONE; }
int local_prepare(int, char**) { return LOCAL_NONE; }
int local_attach(void) { return -1; }
void local_args(int, char**) {}
int local_frame(void) { return 0; }
void local_close(void) {}
void local_clock_set(int, double, double, double) {}
int local_clock(double*, double*, double*) { return 0; }
double local_ahead(double) { return 0; }
void local_start(void) {}
void local_stop(void) {}
void local_swap(void) {}
void local_bring(void) {}
void local_set_screen(int) {}
int local_screen(void) { return 0; }
void local_set_keyboard(int) {}
int local_keyboard(void) { return 0; }
void local_view(LocalView* out) { std::memset(out, 0, sizeof *out); }
int local_split_wanted(float) { return 0; }
int local_split(void) { return 0; }
void local_ask_picture(uint32_t, uint32_t, uint32_t, int, int) {}
void local_wanted_picture(uint32_t* w, uint32_t* h, uint32_t* format, int* layered, int* fps) { *w = *h = *format = 0; *layered = *fps = 0; }
int local_pictures_make(uint32_t, uint32_t, int, LocalPictures*) { return -1; }
int local_picture_next(void) { return 0; }
void local_picture_done(void) {}
int local_picture_take(LocalPictures*) { return -1; }
int local_picture_fresh(void) { return 0; }
int local_picture_count(unsigned*) { return 0; }
int local_event(const SDL_Event*, int, int, int, int, int, int) { return 0; }
int local_pad_taken(uint32_t) { return 0; }
void local_pad_started(uint32_t) {}
void local_pump(void) {}
int local_pad_type(void) { return 0; }
int local_needs_pad(void) { return 0; }
int local_link_up(void) { return 0; }
unsigned local_link_number(void) { return 0; }
int local_link_put(int, const void*, int) { return 0; }
int local_link_get(int, void*, int) { return 0; }
void local_tell_place(int, const char*, const char*) {}
int local_place(char*, size_t, char*, size_t) { return 0; }
void local_tell_here(int) {}
int local_bring_asked(void) { return 0; }
}
#else

namespace fs = std::filesystem;
namespace {

double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
fs::path Path(const std::string& text) { return fs::path(std::u8string(text.begin(), text.end())); }
std::string Text(const fs::path& path) { const std::u8string s = path.u8string(); return std::string(s.begin(), s.end()); }
std::string Env(const char* name) { const char* v = std::getenv(name); return v ? v : ""; }
void SetEnv(const char* name, const std::string& value) {   // empty: removed
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    if (value.empty()) unsetenv(name); else setenv(name, value.c_str(), 1);
#endif
}

// ---- shared memory ----
struct Shared {
    void* at = nullptr;
    std::size_t size = 0;
    std::string name;
#ifdef _WIN32
    HANDLE section = nullptr;
#endif
};
#ifndef _WIN32
#ifdef __linux__
int OpenNamed(const std::string& name, int flags) { return open(("/dev/shm/" + name).c_str(), flags | O_CLOEXEC, 0600); }
void Unname(const std::string& name) { unlink(("/dev/shm/" + name).c_str()); }
#else
int OpenNamed(const std::string& name, int flags) { return shm_open(("/" + name).c_str(), flags, 0600); }
void Unname(const std::string& name) { shm_unlink(("/" + name).c_str()); }
#endif
#endif
bool Map(const std::string& name, std::size_t size, bool make, Shared& out) {
    size = (size + 0xFFFF) & ~std::size_t{0xFFFF};
#ifdef _WIN32
    const std::wstring wide = L"Local\\" + std::wstring(name.begin(), name.end());
    out.section = make ? CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, static_cast<DWORD>(static_cast<unsigned long long>(size) >> 32),
                                            static_cast<DWORD>(size), wide.c_str())
                       : OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, wide.c_str());
    if (out.section) out.at = MapViewOfFile(out.section, FILE_MAP_ALL_ACCESS, 0, 0, size);
    if (!out.at) {
        std::fprintf(stderr, "local: shared memory of %zu KB: error %lu\n", size >> 10, GetLastError());
        if (out.section) CloseHandle(out.section);
        out = {};
        return false;
    }
#else
    const int fd = OpenNamed(name, make ? O_RDWR | O_CREAT | O_EXCL : O_RDWR);
    void* at = MAP_FAILED;
    if (fd >= 0 && (!make || ftruncate(fd, static_cast<off_t>(size)) == 0)) at = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    const int error = errno;
    if (fd >= 0) close(fd);
    if (at == MAP_FAILED) {
        std::fprintf(stderr, "local: shared memory of %zu KB: %s\n", size >> 10, std::strerror(error));
        if (make && fd >= 0) Unname(name);
        out = {};
        return false;
    }
    if (!make) Unname(name);   // (both have it now: nothing is left behind, whatever happens to either)
    out.at = at;
#endif
    out.size = size;
    out.name = name;
    return true;
}
void Unmap(Shared& s) {
    if (!s.at) return;
#ifdef _WIN32
    UnmapViewOfFile(s.at);
    CloseHandle(s.section);
#else
    munmap(s.at, s.size);
#endif
    s = {};
}

// ---- the control block ----
// Messages one after the other, each with its length before it
struct Ring {
    static constexpr std::uint32_t Size = 1u << 20;
    std::atomic<std::uint32_t> written, read;
    std::uint8_t data[Size];
    void Copy(std::uint32_t at, const void* from, std::uint32_t n) {
        at %= Size;
        const std::uint32_t first = std::min(n, Size - at);
        std::memcpy(data + at, from, first);
        std::memcpy(data, static_cast<const std::uint8_t*>(from) + first, n - first);
    }
    void CopyOut(std::uint32_t at, void* to, std::uint32_t n) const {
        at %= Size;
        const std::uint32_t first = std::min(n, Size - at);
        std::memcpy(to, data + at, first);
        std::memcpy(static_cast<std::uint8_t*>(to) + first, data, n - first);
    }
    bool Put(const void* from, std::uint32_t n) {
        const std::uint32_t w = written.load(std::memory_order_relaxed);
        if (Size - (w - read.load(std::memory_order_acquire)) < n + 4) return false;
        Copy(w, &n, 4);
        Copy(w + 4, from, n);
        written.store(w + 4 + n, std::memory_order_release);
        return true;
    }
    int Get(void* to, int room) {
        const std::uint32_t r = read.load(std::memory_order_relaxed);
        if (written.load(std::memory_order_acquire) == r) return 0;
        std::uint32_t n = 0;
        CopyOut(r, &n, 4);
        CopyOut(r + 4, to, std::min(n, static_cast<std::uint32_t>(room)));
        read.store(r + 4 + n, std::memory_order_release);
        return static_cast<int>(std::min(n, static_cast<std::uint32_t>(room)));
    }
};
enum InputKind : std::uint32_t { PadButton, PadAxis, KeyInput, TextInput, MouseMove, MouseButton, MouseWheel, AllUp };
struct Input {
    std::uint32_t kind;
    std::int32_t a, b, c;   // button, down; axis, value; key, down, modifiers (and the scancode in `more`); mouse button, down
    std::uint32_t more;
    float x, y;
    char text[32];
};
constexpr std::uint32_t Fresh = 4;   // beside a place's number: it was not taken yet
struct Control {
    static constexpr std::uint32_t Version = 1;
    std::uint32_t version, size;
    std::uint64_t owner;                      // player 1's process
    std::atomic<std::uint32_t> attached;      // player 2's game has it
    std::atomic<std::uint32_t> quit;          // player 1's: end
    // what player 2's game is to draw
    std::atomic<std::uint32_t> view_w, view_h, format, layered, fps;
    // the display's clock (odd while it changes)
    std::atomic<std::uint32_t> clock_turn;
    std::atomic<std::uint32_t> clock_ok;
    std::atomic<double> period, vblank, hz;
    // where player 1 is (odd while it changes)
    std::atomic<std::uint32_t> place_turn;
    std::atomic<std::uint32_t> playing;
    char area[64], start[100];
    std::atomic<std::uint32_t> bring;         // counts up with each wish
    // what player 2 plays with: 0 nothing yet, 1 a controller, 2 the keyboard and mouse; the number of the change
    std::atomic<std::uint32_t> device, device_number;
    std::atomic<std::int32_t> pad_type;
    char pad_name[96];
    // player 2's
    std::atomic<std::uint32_t> here;          // in player 1's world
    std::atomic<std::uint32_t> typing;        // a text field of their menu is typed in
    std::atomic<std::uint32_t> made, picture_w, picture_h, picture_layers;   // the block of pictures, its number
    std::atomic<std::uint32_t> finished;      // pictures so far
    std::atomic<std::uint32_t> again;         // player 1's: how often one had to be shown again, the next not being there
    std::atomic<std::uint32_t> newest;        // the third place, Fresh when it holds a picture not shown yet
    Ring input;
    Ring link[2][2];                          // [from player 1, from player 2][channel]
};
static_assert(std::atomic<std::uint32_t>::is_always_lock_free && std::atomic<double>::is_always_lock_free, "shared between two programs");

std::mutex lock;                  // the blocks against their end: the window's and the game's threads
std::atomic<int> role{LOCAL_NONE};
Shared control, pictures;
Control* C = nullptr;             // under lock, or on the window's thread, which maps and unmaps it
std::string token;                // the blocks' name
unsigned started = 0;             // player 2's games so far
bool ending = false;              // asked to end
double ending_since = 0, started_at = 0;
std::atomic<bool> other_lives{false};
std::atomic<int> asked{0};        // the menus' wishes (bits)
enum { AskStart = 1, AskStop = 2, AskSwap = 4, AskBring = 8 };
std::vector<std::string> arguments;
std::string note;                 // under lock
std::atomic<int> screen{0}, keyboard{0};
// the controllers (the window's thread)
SDL_JoystickID pad1 = 0, pad2 = 0;
bool with_keyboard = false;       // player 2 has the keyboard
enum class Began { Unknown, Keyboard, Pad } began = Began::Unknown;   // what player 1 started with
std::string began_path;
std::string name1, name2;         // under lock, for the menus
// the pictures
int writing = 0, showing = 2;     // the places this game has; the newest one is the block's (at first 1)
unsigned pictures_made = 0;
unsigned shown_new = 0, shown_again = 0, finished_before = 0;   // (the log's)

// ---- the other game's process ----
#ifdef _WIN32
HANDLE other = nullptr, job = nullptr;
bool Lives() { return other && WaitForSingleObject(other, 0) == WAIT_TIMEOUT; }
int ExitCode() { DWORD code = 0; return other && GetExitCodeProcess(other, &code) ? static_cast<int>(code) : -1; }
void Forget() {
    if (other) CloseHandle(other);
    if (job) CloseHandle(job);   // (ends what is left of it)
    other = job = nullptr;
}
void End() { if (other) TerminateProcess(other, 1); }
std::wstring Wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
std::wstring Quote(const std::string& arg) {   // CommandLineToArgvW's rules
    const std::wstring w = Wide(arg);
    if (!w.empty() && w.find_first_of(L" \t\"") == std::wstring::npos) return w;
    std::wstring q = L"\"";
    std::size_t slashes = 0;
    for (const wchar_t c : w) {
        if (c == L'\\') { ++slashes; continue; }
        if (c == L'"') q.append(slashes * 2 + 1, L'\\');
        else q.append(slashes, L'\\');
        slashes = 0;
        q += c;
    }
    q.append(slashes * 2, L'\\');
    return q + L"\"";
}
bool Spawn(const std::vector<std::string>& args) {
    wchar_t exe[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    std::wstring line = L"\"" + std::wstring(exe) + L"\"";
    for (const std::string& a : args) line += L" " + Quote(a);
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    // in a job that ends with this program, however this one ends
    job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (job) SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof limits);
    if (!CreateProcessW(exe, line.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
        std::fprintf(stderr, "local: player 2's game could not start: error %lu\n", GetLastError());
        Forget();
        return false;
    }
    if (job) AssignProcessToJobObject(job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    other = pi.hProcess;
    return true;
}
std::uint64_t Me() { return GetCurrentProcessId(); }
void OnTime() {}
bool Watch(std::uint64_t owner) { other = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(owner)); return other != nullptr; }
#else
pid_t other = 0;
int exit_code = -1;
bool child = false;   // `other` was started here (else it is the one that started this)
bool Lives() {
    if (other <= 0) return false;
    if (!child) return getppid() == other;
    int status = 0;
    if (waitpid(other, &status, WNOHANG) == 0) return true;
    exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    other = 0;
    return false;
}
int ExitCode() { return exit_code; }
void Forget() { other = 0; }
void End() { if (child && other > 0) kill(other, SIGKILL); }
std::string Program() {
#ifdef __APPLE__
    char buf[4096];
    std::uint32_t n = sizeof buf;
    return _NSGetExecutablePath(buf, &n) == 0 ? buf : "";
#else
    std::error_code e;
    return fs::read_symlink("/proc/self/exe", e).string();
#endif
}
bool Spawn(const std::vector<std::string>& args) {
    const std::string exe = Program();
    std::vector<char*> argv{const_cast<char*>(exe.c_str())};
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    posix_spawn_file_actions_t files;   // (its own log has what it says)
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&files, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
    const int r = posix_spawn(&other, exe.c_str(), &files, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    if (r) { std::fprintf(stderr, "local: player 2's game could not start: %s\n", std::strerror(r)); other = 0; return false; }
    child = true;
    exit_code = -1;
    return true;
}
std::uint64_t Me() { return static_cast<std::uint64_t>(getpid()); }
#ifdef __APPLE__
// macOS slows down the timers of a program that is not in front (App Nap, timer coalescing), and player 2's game never is:
// one in seven of its pictures came late. Both games say that what they do is wanted on time
void OnTime() {
    static bool done = false;
    if (done) return;
    done = true;
    const auto send = reinterpret_cast<id (*)(id, SEL)>(objc_msgSend);
    const auto text = reinterpret_cast<id (*)(id, SEL, const char*)>(objc_msgSend);
    const auto begin = reinterpret_cast<id (*)(id, SEL, std::uint64_t, id)>(objc_msgSend);
    const id process = send(reinterpret_cast<id>(objc_getClass("NSProcessInfo")), sel_registerName("processInfo"));
    const id why = text(reinterpret_cast<id>(objc_getClass("NSString")), sel_registerName("stringWithUTF8String:"), "local co-op");
    const std::uint64_t user_initiated = 0x00FFFFFFull, latency_critical = 0xFF00000000ull;   // (NSActivityOptions)
    const id activity = process && why ? begin(process, sel_registerName("beginActivityWithOptions:reason:"), user_initiated | latency_critical, why) : nullptr;
    if (activity) send(activity, sel_registerName("retain"));   // (it lasts until the program ends)
    std::fprintf(stderr, "local: macOS keeps this game's timers exact: %s\n", activity ? "yes" : "no");
}
#else
void OnTime() {}
#endif
bool Watch(std::uint64_t owner) { other = static_cast<pid_t>(owner); child = false; return true; }
#endif

// ---- player 2's settings and saves ----
std::vector<std::string> Lines(const fs::path& path) {
    std::vector<std::string> out;
    std::ifstream in(path, std::ios::binary);
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        out.push_back(line);
    }
    return out;
}
bool IsKey(const std::string& line, const char* key) { const std::size_t n = std::strlen(key); return line.compare(0, n, key) == 0 && line.size() > n && line[n] == '='; }
// Player 1's settings with player 2's own controls and suit colors (their file's, from the time before) in them. The
// first time, the controls are player 1's and the suit is blue: the two are told apart at a glance
std::string PrepareSettings() {
    const fs::path mine = Path(msr_settings_file()), theirs = mine.parent_path() / "settings-player2.ini";
    std::vector<std::string> controls;
    std::string colors;
    bool had = false;
    std::string group = "[General]";
    for (const std::string& line : Lines(theirs)) {
        had = true;
        if (!line.empty() && line[0] == '[') group = line;
        if (group == "[native_controls]") controls.push_back(line);
        if (group == "[General]" && IsKey(line, "suit_colors")) colors = line.substr(12);
    }
    if (!had) {
        namespace S = MSR::SuitColors;
        S::Colors blue{};
        for (int i = 0; i < S::ColorCount; ++i) blue[i] = S::PartName(i / S::PartCount, i % S::PartCount) ? S::Presets[4].colors[i % S::PartCount] : -1;
        colors = S::ToText(blue);
    }
    std::vector<std::string> out;
    group = "[General]";
    bool general = false;
    const auto own = [&] {   // (right under [General])
        out.push_back("suit_colors=" + colors);
        out.push_back("discord_presence=false");
        out.push_back("original_3ds=false");
        out.push_back("stereo=0");
        general = true;
    };
    for (const std::string& line : Lines(mine)) {
        if (!line.empty() && line[0] == '[') group = line;
        if (group == "[native_controls]" && !controls.empty()) continue;
        if (group == "[General]" && (IsKey(line, "suit_colors") || IsKey(line, "discord_presence") || IsKey(line, "original_3ds") || IsKey(line, "stereo"))) continue;
        out.push_back(line);
        if (line == "[General]" && !general) own();
    }
    if (!general) { out.insert(out.begin(), "[General]"); out.push_back("[General]"); own(); }
    out.insert(out.end(), controls.begin(), controls.end());
    std::ofstream file(theirs, std::ios::binary | std::ios::trunc);
    for (const std::string& line : out) file << line << "\n";
    return Text(theirs);
}
void PrepareSaves() {
    const std::string dir = Env("PWR_SAVE_DIR");
    const fs::path from = (dir.empty() ? fs::path("user") / "native-save" : Path(dir)) / "savedata", to = fs::path("user") / "coop-player2" / "savedata";
    std::error_code e;
    fs::remove_all(to, e);   // (the copy made the last time)
    fs::create_directories(to.parent_path(), e);
    if (fs::exists(from, e)) fs::copy(from, to, fs::copy_options::recursive, e);
    if (e) std::fprintf(stderr, "local: player 1's saves could not be copied for player 2's game (%s): it starts with the game's own options\n", e.message().c_str());
}
std::vector<std::string> Arguments(const std::string& settings) {
    std::vector<std::string> out;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const std::string& a = arguments[i];
        bool left_out = false;
        for (const char* p : {"--fullscreen=", "--layout=", "--window-aspect=", "--bottom-display=", "--resolution=", "--renderer=", "--fps=", "--started-by="})
            left_out = left_out || a.rfind(p, 0) == 0;
        if (a == "--settings") { ++i; continue; }
        if (!left_out) out.push_back(a);
    }
    out.push_back("--player2=" + token);
    out.push_back("--layout=single");
    out.push_back("--renderer=vulkan");
    out.push_back("--resolution=" + std::to_string(video_resolution()));
    out.push_back("--settings");
    out.push_back(settings);
    return out;
}

void SayNote(const std::string& text) {
    const std::lock_guard<std::mutex> guard(lock);
    note = text;
}

// ---- player 1's controllers ----
std::string PadName(SDL_JoystickID id) {
    const char* name = id ? SDL_GetGamepadNameForID(id) : nullptr;
    return name && *name ? name : "Controller";
}
void Send(const Input& in) { if (C && !C->input.Put(&in, sizeof in)) std::fprintf(stderr, "local: player 2's input waits too long: left out\n"); }
void TellDevice() {   // what player 2 plays with, for their game and the menus
    if (!C) return;
    Input up{};
    up.kind = AllUp;
    Send(up);
    const std::string name = with_keyboard ? "Keyboard and mouse" : pad2 ? PadName(pad2) : "";
    std::snprintf(C->pad_name, sizeof C->pad_name, "%s", name.c_str());
    C->pad_type = pad2 ? static_cast<int>(SDL_GetGamepadTypeForID(pad2)) : 0;
    C->device = with_keyboard ? 2 : pad2 ? 1 : 0;
    C->device_number.fetch_add(1, std::memory_order_release);
    std::fprintf(stderr, "[input] local co-op: player 1 plays with %s, player 2 with %s\n",
                 pad1 ? PadName(pad1).c_str() : with_keyboard ? "any other controller" : "the keyboard and mouse", name.empty() ? "nothing yet" : name.c_str());
    const std::lock_guard<std::mutex> guard(lock);
    name1 = pad1 ? PadName(pad1) : with_keyboard ? "Any other controller" : "Keyboard and mouse";
    name2 = name;
}

// ---- player 1's: the start and the end ----
void Begin() {
    const auto fail = [](const char* why) {
        std::fprintf(stderr, "local: %s\n", why);
        SayNote(why);
        msr_state_note("No local co-op: see CO-OP tab");   // (the screen's line has room for 29 letters)
    };
    SayNote("");
    if (role != LOCAL_NONE) return;
    if (!video_split_possible()) return fail("Local co-op needs the Vulkan renderer (the Display tab)");
    if (MSR::Presentation::original.load()) return fail("Local co-op does not work in 3DS mode (the Game tab)");
    if (!coop_game_available()) return fail("Local co-op does not work with the game mod that is on");
    if (began == Began::Unknown)   // started from the launcher: what its button was pressed with
        if (const std::string used = Env("MSR_LOCAL_PAD"); !used.empty()) {
            began = used == "keyboard" ? Began::Keyboard : Began::Pad;
            began_path = used == "keyboard" || used == "pad" ? "" : used;
        }
    msr_settings_save();
    std::random_device random;
    char text[40];
    std::snprintf(text, sizeof text, "msr2ds-%08x%08x", random(), random());
    token = text;
    if (!Map(token, sizeof(Control), true, control)) return fail("Local co-op: no shared memory for the two games");
    std::memset(control.at, 0, sizeof(Control));
    {
        const std::lock_guard<std::mutex> guard(lock);
        C = static_cast<Control*>(control.at);
    }
    C->version = Control::Version;
    C->size = sizeof(Control);
    C->owner = Me();
    C->newest = 1;
    const std::string settings = PrepareSettings();
    PrepareSaves();
    if (!Spawn(Arguments(settings))) {
        const std::lock_guard<std::mutex> guard(lock);
        C = nullptr;
        Unmap(control);
        note = "Player 2's game could not start (see the log)";
        return;
    }
    ++started;
    ending = false;
    started_at = Now();
    showing = 2;
    pictures_made = 0;
    shown_new = shown_again = finished_before = 0;
    with_keyboard = keyboard != 0;
    pad2 = 0;
    other_lives = true;
    role = LOCAL_PLAYER1;
    OnTime();
    TellDevice();
    std::fprintf(stderr, "local: player 2's game is starting\n");
    msr_state_note("Player 2 is on the way");
    CoopLink link;
    link.host = link.local = true;
    coop_game_open(link);
}
void Ended() {   // player 2's game is gone
    const int code = ExitCode();
    const bool wanted = ending || (C && C->quit);
    std::fprintf(stderr, "local: player 2's game ended (%d) after %.0f s\n", code, Now() - started_at);
    coop_game_stop();
    video_split_release();   // (the GPU lets go of the pictures before their memory goes)
    {
        const std::lock_guard<std::mutex> guard(lock);
        role = LOCAL_NONE;
        other_lives = false;
        C = nullptr;
        Unmap(pictures);
#ifndef _WIN32
        if (!control.name.empty()) Unname(control.name);   // (it may have ended before it had opened it)
#endif
        Unmap(control);
        if (!wanted && code != 0) note = "Player 2's game stopped by itself: its log, the newest ending in -player2, says why";
    }
    Forget();
    pad1 = pad2 = 0;
    began = Began::Unknown;
    with_keyboard = false;
    msr_state_note(wanted || code == 0 ? "Player 2 has left" : "Player 2's game stopped");
}

bool IsHotkey(const SDL_KeyboardEvent& k) { return k.key == SDLK_F11 || (k.key == SDLK_RETURN && (k.mod & SDL_KMOD_ALT)); }

SDL_Joystick* virtual_pad = nullptr;   // player 2's game's
SDL_JoystickID virtual_id = 0;
std::uint32_t device_seen = 0;

}   // namespace

extern "C" {

int local_role(void) { return role.load(std::memory_order_relaxed); }

// ---- main.c ----
int local_prepare(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (std::strncmp(argv[i], "--player2=", 10) != 0) continue;
        token = argv[i] + 10;
        role = LOCAL_PLAYER2;
        SetEnv("PWR_SAVE_DIR", "user/coop-player2");
        SetEnv("RECOMP_SAVES_OFF", "1");   // (save sync is for player 1's saves)
        for (const char* v : {"MSR_COOP", "MSR_COOP_CODE", "MSR_COOP_FILE", "MSR_COOP_TOKEN", "MSR_COOP_PUBLIC", "MSR_COOP_NAME", "MSR_LOCAL_PAD",
                              "PWR_COOP_HOST", "PWR_COOP_JOIN", "PWR_TEST_PAD", "PWR_TEST_PAD2", "PWR_QUICK_LOAD_AT", "PWR_QUICK_SAVE_AT", "PWR_TEST_LOCAL"})
            SetEnv(v, "");
        SetEnv("PWR_COOP_CONSOLE", Env("PWR_COOP_CONSOLE2"));   // (tests)
        SetEnv("PWR_DSP_WAV", Env("PWR_DSP_WAV2"));
        // player 1's game has the controllers; this one only its virtual one
        for (const char* hint : {SDL_HINT_JOYSTICK_HIDAPI, SDL_HINT_XINPUT_ENABLED, SDL_HINT_JOYSTICK_WGI, SDL_HINT_JOYSTICK_RAWINPUT,
                                 SDL_HINT_JOYSTICK_DIRECTINPUT, SDL_HINT_JOYSTICK_GAMEINPUT, SDL_HINT_JOYSTICK_MFI, SDL_HINT_JOYSTICK_IOKIT})
            SDL_SetHint(hint, "0");
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");   // (no second icon in the Dock)
        break;
    }
    return role;
}
int local_attach(void) {
    if (!Map(token, sizeof(Control), false, control)) return -1;
    C = static_cast<Control*>(control.at);
    if (C->version != Control::Version || C->size != sizeof(Control) || !Watch(C->owner) || !Lives()) {
        std::fprintf(stderr, "local: player 1's game is not there, or another version\n");
        return -1;
    }
    other_lives = true;
    C->attached = 1;
    OnTime();
    std::fprintf(stderr, "local: this is player 2's game\n");
    return 0;
}
void local_args(int argc, char** argv) { arguments.assign(argv + (argc > 0), argv + argc); }

int local_frame(void) {
    if (role == LOCAL_PLAYER2) {
        if (!Lives()) { other_lives = false; std::fprintf(stderr, "local: player 1's game is gone\n"); return 1; }
        if (C->quit) { std::fprintf(stderr, "local: player 1 ended the local co-op\n"); return 1; }
        const int wish = asked.exchange(0);
        if (wish & AskStop) { std::fprintf(stderr, "local: player 2 leaves\n"); C->quit = 1; return 1; }
        if (wish & AskBring) C->bring.fetch_add(1);
        C->typing = msr_overlay_typing() != 0;
        static int rate = 0;   // player 1's frame rate, also when it changes
        if (const int fps = static_cast<int>(C->fps.load()); fps && fps != rate) { rate = fps; main_set_frame_rate(fps); }
        return 0;
    }
    static double test_at = -1;   // PWR_TEST_LOCAL=<s>: started at that run time (tests: their state is loaded before)
    if (test_at < 0) { const double after = std::atof(Env("PWR_TEST_LOCAL").c_str()); test_at = after > 0 ? Now() + after : 0; }
    if (test_at > 0 && Now() >= test_at) { test_at = 0; local_start(); }
    const int wish = asked.load();
    if (wish & AskStart) {   // (not while the shaders are being made: both games would make them all at once)
        int built = 0, total = 0;
        if (!pica_vk_preload_progress(&built, &total)) { asked.fetch_and(~AskStart); Begin(); }
    }
    if (role != LOCAL_PLAYER1) { asked.fetch_and(AskStart); return 0; }
    asked.fetch_and(AskStart);
    if (wish & AskStop && !ending) { ending = true; ending_since = Now(); C->quit = 1; std::fprintf(stderr, "local: player 1 ends the local co-op\n"); }
    if (wish & AskBring) C->bring.fetch_add(1);
    if (wish & AskSwap) {
        if (with_keyboard) { with_keyboard = false; pad2 = pad1; pad1 = 0; }
        else if (!pad1 && pad2) { pad1 = pad2; pad2 = 0; with_keyboard = true; }
        else std::swap(pad1, pad2);
        keyboard = with_keyboard;
        TellDevice();
    } else if (with_keyboard != (keyboard != 0)) {   // chosen on the CO-OP tab
        with_keyboard = keyboard != 0;
        if (with_keyboard && pad2) { if (!pad1) pad1 = pad2; pad2 = 0; }
        TellDevice();
    }
    if (!Lives()) { Ended(); return 0; }
    static bool typing = false;   // (the window gives typed text only while it is asked for it: overlay_host.cpp)
    if (const bool now = with_keyboard && C->typing; now != typing && !msr_overlay_typing()) { typing = now; if (now) SDL_StartTextInput(video_window()); else SDL_StopTextInput(video_window()); }
    if (ending && Now() - ending_since > 5) { std::fprintf(stderr, "local: player 2's game does not end: stopped\n"); ending_since = Now(); End(); }
    return 0;
}
void local_close(void) {
    if (role == LOCAL_PLAYER1) {
        if (C) C->quit = 1;
        for (int i = 0; i < 300 && Lives(); ++i) SDL_Delay(10);
        if (Lives()) { std::fprintf(stderr, "local: player 2's game does not end: stopped\n"); End(); }
        Forget();
    }
    // (the blocks go with the program: the game's threads may still look at them)
#ifndef _WIN32
    if (!control.name.empty()) Unname(control.name);
    if (!pictures.name.empty()) Unname(pictures.name);
#endif
}
void local_clock_set(int ok, double period, double vblank, double hz) {
    if (role != LOCAL_PLAYER1 || !C) return;
    C->clock_turn.fetch_add(1);
    C->clock_ok = ok != 0; C->period = period; C->vblank = vblank; C->hz = hz;
    C->clock_turn.fetch_add(1);
}
int local_clock(double* period, double* vblank, double* hz) {
    if (role != LOCAL_PLAYER2 || !C) return 0;
    for (int i = 0; i < 100; ++i) {
        const std::uint32_t turn = C->clock_turn;
        const int ok = static_cast<int>(C->clock_ok.load());
        *period = C->period; *vblank = C->vblank; *hz = C->hz;
        if (!(turn & 1) && C->clock_turn == turn) return ok;
    }
    return 0;
}

// Player 2's picture has to be finished when player 1's game puts its own together: its game's ticks come before player
// 1's by the time it needs. 5 ms is enough where the GPU has room; where pictures come late although this game keeps its
// frame rate (not while it loads), a tenth of a frame more at a time, up to eight tenths
double local_ahead(double step) {
    static double ahead = 0, of = 0, looked = 0;
    static std::uint32_t finished = 0, again = 0;
    if (!C) return 0;
    if (of != step) { of = step; ahead = step > .012 ? .005 : step * .5; looked = 0; }
    const double now = Now();
    if (now - looked < 1) return ahead;
    const std::uint32_t f = C->finished, a = C->again;
    const bool kept_up = looked > 0 && now - looked < 1.5 && (f - finished) * step > .9 * (now - looked);
    if (kept_up && a - again >= 2 && ahead < step * .75) {
        ahead += step * .1;
        std::fprintf(stderr, "local: %u of player 2's pictures were late in a second: made %.1f ms ahead now\n", a - again, ahead * 1000);
    }
    looked = now; finished = f; again = a;
    return ahead;
}

// ---- the menus ----
void local_start(void) { asked.fetch_or(AskStart); }
void local_stop(void) { asked.fetch_and(~AskStart); asked.fetch_or(AskStop); }
void local_swap(void) { asked.fetch_or(AskSwap); }
void local_bring(void) { asked.fetch_or(AskBring); }
void local_set_screen(int how) { screen = std::clamp(how, 0, 2); }
int local_screen(void) { return screen; }
void local_set_keyboard(int on) { keyboard = on != 0; }
int local_keyboard(void) { return keyboard; }
void local_view(LocalView* out) {
    const std::lock_guard<std::mutex> guard(lock);
    std::memset(out, 0, sizeof *out);
    out->role = role;
    out->on = role != LOCAL_NONE || (asked & AskStart) != 0;
    out->here = C && C->here;
    std::snprintf(out->note, sizeof out->note, "%s", note.c_str());
    if (role == LOCAL_PLAYER2 && C) std::snprintf(out->player2, sizeof out->player2, "%s", C->pad_name);
    else {
        std::snprintf(out->player1, sizeof out->player1, "%s", name1.c_str());
        std::snprintf(out->player2, sizeof out->player2, "%s", name2.c_str());
    }
}

// ---- the pictures ----
int local_split_wanted(float aspect) {   // side by side where each half is still about as wide as the game's own view
    return screen ? screen.load() : aspect >= 2.f ? 1 : 2;
}
int local_split(void) { return role == LOCAL_PLAYER1 && C && C->here && !ending; }
void local_ask_picture(uint32_t w, uint32_t h, uint32_t format, int layered, int fps) {
    if (role != LOCAL_PLAYER1 || !C) return;
    C->format = format; C->layered = layered != 0; C->fps = static_cast<std::uint32_t>(fps);
    C->view_w = w; C->view_h = h;
}
void local_wanted_picture(uint32_t* w, uint32_t* h, uint32_t* format, int* layered, int* fps) {
    *w = C ? C->view_w.load() : 0; *h = C ? C->view_h.load() : 0; *format = C ? C->format.load() : 0;
    *layered = C && C->layered; *fps = C ? static_cast<int>(C->fps.load()) : 0;
    if (!*w || !*h) { *w = 800; *h = 480; }   // (player 1's game has not said yet)
}
static void Describe(LocalPictures* out, uint32_t w, uint32_t h, int layers) {
    out->at = pictures.at; out->size = pictures.size; out->w = w; out->h = h; out->layers = layers; out->made = pictures_made;
    out->place = ((static_cast<std::size_t>(w) * h * 4 * layers) + 0xFFFF) & ~std::size_t{0xFFFF};
}
int local_pictures_make(uint32_t w, uint32_t h, int layers, LocalPictures* out) {
    LocalPictures p{};
    Describe(&p, w, h, layers);
    Shared fresh;
    if (!Map(token + "p" + std::to_string(pictures_made + 1), p.place * 3, true, fresh)) return -1;
#ifndef _WIN32
    if (!pictures.name.empty()) Unname(pictures.name);   // (player 1's game may not have opened the one before)
#endif
    Unmap(pictures);
    pictures = fresh;
    ++pictures_made;
    writing = 0;
    C->made = 0;       // (none while it changes)
    C->newest = 1;
    C->picture_w = w; C->picture_h = h; C->picture_layers = static_cast<std::uint32_t>(layers);
    C->made.store(pictures_made, std::memory_order_release);
    Describe(out, w, h, layers);
    return 0;
}
int local_picture_next(void) { return writing; }
void local_picture_done(void) { C->finished.fetch_add(1); writing = static_cast<int>(C->newest.exchange(static_cast<std::uint32_t>(writing) | Fresh, std::memory_order_acq_rel) & 3); }
int local_picture_fresh(void) { return role == LOCAL_PLAYER1 && C && (C->newest.load(std::memory_order_acquire) & Fresh) != 0; }
int local_picture_take(LocalPictures* out) {
    if (role != LOCAL_PLAYER1 || !C) return -1;
    const unsigned made = C->made.load(std::memory_order_acquire);
    if (!made) return -1;
    static bool any = false;
    if (made != pictures_made || !pictures.at) {   // a block of another size
        const uint32_t w = C->picture_w, h = C->picture_h;
        const int layers = static_cast<int>(C->picture_layers.load());
        LocalPictures p{};
        Describe(&p, w, h, layers);
        Shared fresh;
        video_split_release();
        if (!w || !h || w > 16384 || h > 16384 || layers < 1 || layers > 2 || !Map(token + "p" + std::to_string(made), p.place * 3, false, fresh)) return -1;
        const std::lock_guard<std::mutex> guard(lock);
        Unmap(pictures);
        pictures = fresh;
        pictures_made = made;
        showing = 2;
        any = false;
    }
    Describe(out, C->picture_w, C->picture_h, static_cast<int>(C->picture_layers.load()));
    if (C->newest.load(std::memory_order_acquire) & Fresh) {
        showing = static_cast<int>(C->newest.exchange(static_cast<std::uint32_t>(showing), std::memory_order_acq_rel) & 3);
        any = true;
        ++shown_new;
    } else if (any) { ++shown_again; C->again.fetch_add(1); }
    return any ? showing : -1;
}
int local_picture_count(unsigned n[3]) {
    if (role != LOCAL_PLAYER1 || !C || !(shown_new + shown_again)) return 0;
    const unsigned finished = C->finished, made = finished - finished_before;
    n[0] = shown_new; n[1] = shown_again; n[2] = made > shown_new ? made - shown_new : 0;
    finished_before = finished; shown_new = shown_again = 0;
    return 1;
}

// ---- input ----
int local_pad_taken(uint32_t id) { return role == LOCAL_PLAYER1 && pad2 && id == pad2; }
void local_pad_started(uint32_t id) {   // (in the game's menu: what chose it; from the launcher: MSR_LOCAL_PAD)
    const char* path = id ? SDL_GetGamepadPathForID(id) : nullptr;
    began = id ? Began::Pad : Began::Keyboard;
    began_path = path ? path : "";
    pad1 = id;
    pad2 = 0;
}
// A button on controller `id`, which is not player 2's: whose is it?
static bool Claims(SDL_JoystickID id) {   // true: player 2's from now on
    if (pad2 || with_keyboard || id == pad1) { if (!pad1 && id != pad2) { pad1 = id; TellDevice(); } return false; }
    if (!pad1) {
        const char* path = SDL_GetGamepadPathForID(id);
        int count = 0;
        SDL_free(SDL_GetGamepads(&count));
        const bool first = began == Began::Pad ? began_path.empty() || (path && began_path == path) : count > 1;
        if (first) { pad1 = id; TellDevice(); return false; }   // (with one controller beside the keyboard, it is player 2's)
    }
    pad2 = id;
    TellDevice();
    return true;
}
int local_event(const SDL_Event* e, int window_w, int window_h, int x2, int y2, int w2, int h2) {
    (void)window_w; (void)window_h;
    if (role != LOCAL_PLAYER1 || !C) return 0;
    Input in{};
    switch (e->type) {
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        if (!pad2 || e->gbutton.which != pad2) return down && SDL_IsGamepad(e->gbutton.which) && Claims(e->gbutton.which) ? 2 : 0;
        in.kind = PadButton; in.a = e->gbutton.button; in.b = down;
        Send(in);
        return 1;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (!pad2 || e->gaxis.which != pad2) return 0;
        in.kind = PadAxis; in.a = e->gaxis.axis; in.b = e->gaxis.value;
        Send(in);
        return 1;
    case SDL_EVENT_GAMEPAD_REMOVED:
        if (e->gdevice.which == pad2 && pad2) { pad2 = 0; TellDevice(); }
        else if (e->gdevice.which == pad1 && pad1) { pad1 = 0; TellDevice(); }
        return 0;   // (video.c closes it)
    default: break;
    }
    if (!with_keyboard) return 0;
    const float kx = w2 > 0 ? static_cast<float>(C->view_w.load()) / static_cast<float>(w2) : 1, ky = h2 > 0 ? static_cast<float>(C->view_h.load()) / static_cast<float>(h2) : 1;
    const auto place = [&](float x, float y) { in.x = (x - static_cast<float>(x2)) * kx; in.y = (y - static_cast<float>(y2)) * ky; };
    switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        if (IsHotkey(e->key)) return 0;   // (the window's)
        if (e->key.repeat) return 1;
        in.kind = KeyInput; in.a = static_cast<std::int32_t>(e->key.key); in.b = e->type == SDL_EVENT_KEY_DOWN; in.c = e->key.mod; in.more = e->key.scancode;
        break;
    case SDL_EVENT_TEXT_INPUT:
        in.kind = TextInput;
        std::snprintf(in.text, sizeof in.text, "%s", e->text.text);
        break;
    case SDL_EVENT_MOUSE_MOTION: in.kind = MouseMove; in.a = static_cast<std::int32_t>(e->motion.state); place(e->motion.x, e->motion.y); break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        in.kind = MouseButton; in.a = e->button.button; in.b = e->type == SDL_EVENT_MOUSE_BUTTON_DOWN; place(e->button.x, e->button.y);
        break;
    case SDL_EVENT_MOUSE_WHEEL: in.kind = MouseWheel; in.x = e->wheel.x; in.y = e->wheel.y; in.a = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED; break;
    default: return 0;
    }
    Send(in);
    return 1;
}

int local_pad_type(void) { return C ? C->pad_type.load() : 0; }
int local_needs_pad(void) { return role == LOCAL_PLAYER2 && C && C->device == 0; }

void local_pump(void) {
    if (role != LOCAL_PLAYER2 || !C) return;
    if (const std::uint32_t number = C->device_number.load(std::memory_order_acquire); number != device_seen) {   // another device
        device_seen = number;
        if (virtual_pad) { SDL_CloseJoystick(virtual_pad); SDL_DetachVirtualJoystick(virtual_id); virtual_pad = nullptr; virtual_id = 0; }
        if (C->device == 1) {
            SDL_VirtualJoystickDesc d;
            SDL_INIT_INTERFACE(&d);
            d.type = SDL_JOYSTICK_TYPE_GAMEPAD;
            d.name = LOCAL_PAD_NAME;
            d.naxes = SDL_GAMEPAD_AXIS_COUNT;
            d.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
            d.axis_mask = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1;
            d.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
            virtual_id = SDL_AttachVirtualJoystick(&d);
            virtual_pad = virtual_id ? SDL_OpenJoystick(virtual_id) : nullptr;
            if (!virtual_pad) std::fprintf(stderr, "local: player 2's controller: %s\n", SDL_GetError());
            else for (const int t : {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER}) SDL_SetJoystickVirtualAxis(virtual_pad, t, -32768);
        }
    }
    // A button that goes down and up between two looks is down for one of them: the rest waits for the next
    static Input held;
    static bool holds = false;
    std::uint32_t touched = 0;
    for (;;) {
        Input in;
        if (holds) { in = held; holds = false; }
        else if (C->input.Get(&in, sizeof in) != static_cast<int>(sizeof in)) break;
        SDL_Event e{};
        e.common.timestamp = SDL_GetTicksNS();
        switch (in.kind) {
        case PadButton:
            if (in.a < 0 || in.a >= SDL_GAMEPAD_BUTTON_COUNT) break;
            if (touched >> in.a & 1) { held = in; holds = true; return; }
            touched |= 1u << in.a;
            if (virtual_pad) SDL_SetJoystickVirtualButton(virtual_pad, in.a, in.b != 0);
            break;
        case PadAxis: {
            if (in.a < 0 || in.a >= SDL_GAMEPAD_AXIS_COUNT || !virtual_pad) break;
            const bool trigger = in.a == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || in.a == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;   // (a trigger's whole way is the axis')
            SDL_SetJoystickVirtualAxis(virtual_pad, in.a, static_cast<Sint16>(std::clamp(trigger ? in.b * 2 - 32768 : in.b, -32768, 32767)));
            break;
        }
        case KeyInput:
            e.type = in.b ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            e.key.key = static_cast<SDL_Keycode>(in.a); e.key.scancode = static_cast<SDL_Scancode>(in.more);
            e.key.mod = static_cast<SDL_Keymod>(in.c); e.key.down = in.b != 0;
            SDL_PushEvent(&e);
            break;
        case TextInput: {
            static char kept[16][32];   // (SDL's event points at its text)
            static int at = 0;
            at = (at + 1) % 16;
            std::memcpy(kept[at], in.text, sizeof kept[at]);
            kept[at][31] = 0;
            e.type = SDL_EVENT_TEXT_INPUT; e.text.text = kept[at];
            SDL_PushEvent(&e);
            break;
        }
        case MouseMove: e.type = SDL_EVENT_MOUSE_MOTION; e.motion.state = static_cast<SDL_MouseButtonFlags>(in.a); e.motion.x = in.x; e.motion.y = in.y; SDL_PushEvent(&e); break;
        case MouseButton:
            e.type = in.b ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
            e.button.button = static_cast<Uint8>(in.a); e.button.down = in.b != 0; e.button.clicks = 1; e.button.x = in.x; e.button.y = in.y;
            SDL_PushEvent(&e);
            break;
        case MouseWheel:
            e.type = SDL_EVENT_MOUSE_WHEEL; e.wheel.x = in.x; e.wheel.y = in.y; e.wheel.direction = in.a ? SDL_MOUSEWHEEL_FLIPPED : SDL_MOUSEWHEEL_NORMAL;
            SDL_PushEvent(&e);
            break;
        case AllUp:
            if (virtual_pad) {
                for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b) SDL_SetJoystickVirtualButton(virtual_pad, b, false);
                for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; ++a)
                    SDL_SetJoystickVirtualAxis(virtual_pad, a, a == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || a == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER ? -32768 : 0);
            }
            break;
        default: break;
        }
    }
}

// ---- the co-op link ----
int local_link_up(void) {
    const std::lock_guard<std::mutex> guard(lock);
    return role != LOCAL_NONE && C && C->attached && !C->quit && other_lives;
}
unsigned local_link_number(void) { return started; }
int local_link_put(int channel, const void* data, int size) {
    const std::lock_guard<std::mutex> guard(lock);
    return C && size > 0 && C->link[role == LOCAL_PLAYER2][channel & 1].Put(data, static_cast<std::uint32_t>(size));
}
int local_link_get(int channel, void* data, int size) {
    const std::lock_guard<std::mutex> guard(lock);
    return C ? C->link[role == LOCAL_PLAYER2 ? 0 : 1][channel & 1].Get(data, size) : 0;
}

// ---- the game's thread ----
void local_tell_place(int playing, const char* area, const char* start) {
    const std::lock_guard<std::mutex> guard(lock);
    if (role != LOCAL_PLAYER1 || !C) return;
    if (C->playing == static_cast<std::uint32_t>(playing) && !std::strncmp(C->area, area, sizeof C->area) && !std::strncmp(C->start, start, sizeof C->start)) return;
    C->place_turn.fetch_add(1);
    C->playing = static_cast<std::uint32_t>(playing);
    std::snprintf(C->area, sizeof C->area, "%s", area);
    std::snprintf(C->start, sizeof C->start, "%s", start);
    C->place_turn.fetch_add(1);
}
int local_place(char* area, size_t area_n, char* start, size_t start_n) {
    const std::lock_guard<std::mutex> guard(lock);
    if (role != LOCAL_PLAYER2 || !C) return 0;
    for (int i = 0; i < 100; ++i) {
        const std::uint32_t turn = C->place_turn;
        const int playing = static_cast<int>(C->playing.load());
        std::snprintf(area, area_n, "%s", C->area);
        std::snprintf(start, start_n, "%s", C->start);
        if (!(turn & 1) && C->place_turn == turn) return playing;
    }
    return 0;
}
void local_tell_here(int here) {
    const std::lock_guard<std::mutex> guard(lock);
    if (role == LOCAL_PLAYER2 && C) C->here = here != 0;
}
int local_bring_asked(void) {
    const std::lock_guard<std::mutex> guard(lock);
    static std::uint32_t seen = 0;
    if (role != LOCAL_PLAYER2 || !C || C->bring == seen) return 0;
    seen = C->bring;
    return 1;
}

}   // extern "C"
#endif
