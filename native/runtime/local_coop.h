/* Local co-op (msr/local_coop.cpp): two players on one computer, in one window. Player 1's game has the window, the
 * controllers and the keyboard; it starts player 2's, a second copy of this program without a window. What goes between
 * the two is in shared memory: player 2's input and the size of their view one way, their finished picture the other,
 * and the co-op link both ways (coop_net.cpp). Not on Android. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
union SDL_Event;

enum { LOCAL_NONE, LOCAL_PLAYER1, LOCAL_PLAYER2 };
int local_role(void);                  /* what this game is now; LOCAL_PLAYER1 from its start of player 2's to that one's end */

/* main.c */
int  local_prepare(int argc, char **argv);   /* before anything else: started as player 2's game (its environment is set) */
int  local_attach(void);                     /* player 2's: 0 once player 1's game was found */
void local_args(int argc, char **argv);      /* player 1's: what this game was started with, for player 2's */
int  local_frame(void);                      /* each pass of the main loop; 1: this game is to end (player 2's) */
void local_close(void);                      /* the game ends */
void local_clock_set(int ok, double period, double vblank, double hz);   /* player 1's: the display's clock, for both */
int  local_clock(double *period, double *vblank, double *hz);            /* player 2's: that clock */
double local_ahead(double step);             /* player 2's, each tick: how long before player 1's its own comes */

/* the menus (any thread; done in local_frame) */
void local_start(void);
void local_stop(void);                       /* player 1's: ends player 2's game; player 2's: leaves */
void local_swap(void);                       /* the two players' controllers change hands */
void local_bring(void);                      /* player 2 to where player 1 is */
void local_set_screen(int how);              /* 0 by the window's shape, 1 side by side, 2 top and bottom */
int  local_screen(void);
void local_set_keyboard(int on);             /* player 2 plays with the keyboard and mouse (player 1 with a controller) */
int  local_keyboard(void);
typedef struct {
    int on, role, here;                      /* started; which player this is; player 2 is in the game */
    char player1[96], player2[96];           /* what each plays with ("" for player 2: nothing yet) */
    char note[160];                          /* what went wrong the last time */
} LocalView;
void local_view(LocalView *out);

/* video.c: the two views */
int  local_split_wanted(float window_aspect);   /* player 1's: 1 side by side, 2 top and bottom */
int  local_split(void);                         /* ...and while player 2 is in the game, else 0 */
void local_ask_picture(uint32_t w, uint32_t h, uint32_t format, int layered, int fps);   /* player 1's: player 2's view */
void local_wanted_picture(uint32_t *w, uint32_t *h, uint32_t *format, int *layered, int *fps);   /* player 2's: the same */
/* The pictures: three places in a block of shared memory of player 2's making, each with the game's picture and, when
   layered (HDR), the interface's after it, tightly packed rows of 4 bytes. Player 2's game fills one while player 1's
   shows another; the third is the newest finished one. */
typedef struct { void *at; size_t size, place; uint32_t w, h; int layers; unsigned made; } LocalPictures;
int  local_pictures_make(uint32_t w, uint32_t h, int layers, LocalPictures *out);   /* player 2's: 0 when made */
int  local_picture_next(void);                  /* player 2's: the place to fill */
void local_picture_done(void);                  /* player 2's: it is filled */
int  local_picture_take(LocalPictures *out);    /* player 1's: the place to show (-1: none yet) and the block it is in */
int  local_picture_fresh(void);                 /* player 1's: one is finished that was not taken yet */
int  local_picture_count(unsigned n[3]);        /* player 1's, since the last call: new ones shown, shown again, never shown (0: none at all) */

/* video.c: input. Player 1's: 1 when the event was player 2's and went to them, 2 when a controller became theirs now */
int  local_event(const union SDL_Event *e, int window_w, int window_h, int x2, int y2, int w2, int h2);
int  local_pad_taken(uint32_t id);              /* the controller is player 2's */
void local_pad_started(uint32_t id);            /* player 1 uses this controller as local co-op starts (0: the keyboard) */
#define LOCAL_PAD_NAME "msr2ds player 2"
void local_pump(void);                          /* player 2's: what came for them, into SDL */
int  local_pad_type(void);                      /* player 2's: what their controller is (SDL_GamepadType) */
int  local_needs_pad(void);                     /* player 2's: no controller is theirs yet */

/* coop_net.cpp: the link. Channel 0 keeps everything, in order (0: full, try again); 1 may lose some */
int  local_link_up(void);
unsigned local_link_number(void);               /* another number for another start of player 2's game */
int  local_link_put(int channel, const void *data, int size);
int  local_link_get(int channel, void *data, int size);   /* the next one's size, 0 for none */

/* coop.cpp (the game's thread) */
void local_tell_place(int playing, const char *area, const char *start);   /* player 1's: in play, where, its checkpoint */
int  local_place(char *area, size_t area_n, char *start, size_t start_n);  /* player 2's: player 1 is in play; where */
void local_tell_here(int here);                 /* player 2's: in player 1's world, ready to be shown */
int  local_bring_asked(void);                   /* player 2's: once for each local_bring */

#ifdef __cplusplus
}
#endif
