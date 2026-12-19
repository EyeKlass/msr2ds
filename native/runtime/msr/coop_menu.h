// The CO-OP page of the launcher and of the game's menu, behind the scenes (coop_menu.cpp): hosting, joining, the join
// code, and the host's save fetched for the one who joins.
#pragma once
#include <string>
#include "coop_net.h"

void coop_menu_start(const std::string& user_folder, bool in_game);
bool coop_menu_changed();   // since the last coop_menu_view (looked at each frame)
struct CoopView {
    bool available = true;      // the running game has it (not with a mod that changes the game's code)
    bool online = true;         // this build has online co-op's libraries
    bool on = false, hosting = false, linked = false;
    bool failed = false;        // the link stopped trying: the status says why
    bool fetching = false;      // the launcher: joining, the host's save not here yet
    std::string code, status, note;
    bool note_bad = false;
    bool open_to_anyone = false;   // hosting puts the game in the list of open games, under `name`
    std::string name;
    std::vector<CoopRoom> rooms;   // the launcher: the open games, while its CO-OP tab shows them
    bool looking = false;          // "Join any public room": looking for one
};
CoopView coop_menu_view();
void coop_menu_host();                        // in the game: now; in the launcher: for the game about to start
void coop_menu_join(const std::string& typed);   // the launcher: the host's code
void coop_menu_stop();
void coop_menu_open_to_anyone(bool open);
void coop_menu_name(const std::string& typed);
std::string coop_menu_own_name();              // "Player 1" or "Player 2" without one of their own
std::string coop_clean_name(const std::string& typed);   // letters, digits, spaces and a few marks, 16 at most
void coop_menu_join_any();                    // the launcher: the fullest open game that takes a player (8 s to find one)
void coop_menu_browse();                      // the launcher's CO-OP tab shows: the list of open games is wanted
// The launcher, each frame: true once the game should start, with the environment set for it (coop_menu_started clears it)
bool coop_menu_tick();
void coop_menu_started();

// The game's side (coop.cpp)
void coop_game_open(const CoopLink& link);    // from any thread: done on the game's
void coop_game_stop();
bool coop_game_available();
// The save's files as one message, and back (CoopService messages)
enum CoopServiceKind : unsigned char { SaveRequest = CoopService + 1, SaveFiles = CoopService + 2 };
std::string coop_pack_save();                 // the game's, as they are on disk
// Into `folder`/savedata; file: the one last played, from 1. False with the reason in `why`
bool coop_unpack_save(const std::string& message, const std::string& folder, int& file, std::string& why);
