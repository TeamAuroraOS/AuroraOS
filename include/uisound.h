#ifndef AURORA_UISOUND_H
#define AURORA_UISOUND_H

#include "aurora.h"

/* The OS's own sounds from assets.pak (startup, the menu sounds, aShop's music
 * and install chime), decoded into FCRAM nothing else uses, from here to
 * 0x28000000 (the end of Old 3DS FCRAM), and played on app voices, which are
 * free while the OS runs. The Home Menu's song does not fit there; see
 * UiSound.c. */
#define UI_SOUND_ADDR 0x27D80000u

/* The USER_SOUND_* bits of the sounds turned off. */
void ui_sound_config(u8 off);

/* Configure optional custom theme audio paths (WAV files; "" = built-in). */
void ui_sound_set_theme(const char *bgm_path, const char *select_path,
                        const char *back_path, const char *move_path);
/* Reload theme BGM and menu SFX immediately after switching themes. */
void ui_sound_reload_theme(void);

/* Loads the menu sounds and, when `startup` is set, plays the startup sound.
 * Mounts the card itself. The Home Menu's song follows, from
 * ui_sound_home_tick(). */
void ui_sound_boot(int startup);

/* The Home Menu's song. Call the tick on every pass of the menu's loop: it
 * loads the song a slice at a time and starts it once the startup sound is
 * over. Leave stops it as something opens and enter restarts it from the top
 * on the way back. */
void ui_sound_home_tick(void);
void ui_sound_home_leave(void);
void ui_sound_home_enter(void);
/* 3D Model used the memory of the menu's song and the screens' songs: load them
 * again when they are next wanted. */
void ui_sound_home_lost(void);
/* The lid closed: quiet until it opens and the screen reads its keys again. */
void ui_sound_lid_closed(void);

/* The songs of the screens that have one, looped. */
typedef enum { UI_SONG_FILES, UI_SONG_SETTINGS, UI_SONG_SETUP, UI_SONG_COUNT } UiSong;

/* Reads the song in and lets ui_sound_song_tick() decode and start it; does
 * nothing when it is already on. `mounted` says the caller has the card
 * mounted; otherwise this mounts it and unmounts it again. */
void ui_sound_song_start(UiSong song, int mounted);
void ui_sound_song_stop(void);
/* Stops the song because its memory is about to be used, by 3D Model or an app
 * being loaded. ui_sound_song_start() reads it in again. */
void ui_sound_song_lost(void);
/* Called wherever a screen reads its keys. Never touches the card. */
void ui_sound_song_tick(void);

/* The loading sound, looped in place of whatever music is on, for a screen that
 * waits for the network or for something to load. Start it once that screen is
 * drawn and before any Wi-Fi command is posted: the core plays nothing new
 * during one. Starting it again while it is on does nothing. `mounted` as
 * above. The screen's own song comes back, from the top, after the stop. */
void ui_sound_loading_start(int mounted);
void ui_sound_loading_stop(void);
/* Something wrote over the loading sound's memory: read it in again when it is
 * next wanted. */
void ui_sound_loading_lost(void);

void ui_sound_banner_play(u32 addr, u32 samples, u32 rate);
void ui_sound_banner_stop(void);

/* Something chosen with A or a tap, a step back, the selection moving. */
void ui_sound_select(void);
void ui_sound_back(void);
void ui_sound_move(void);
/* For a message that A, B or a tap closed: back for B, else select. */
void ui_sound_close(u32 keys);

/* Loads aShop's music and chime from a card the caller has mounted. */
void ui_sound_shop_load(void);
/* Starts the music looping, now or once the core is free. */
void ui_sound_shop_start(void);
void ui_sound_shop_chime(void);
void ui_sound_shop_stop(void);

#endif
