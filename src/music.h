/* ==========================================================
   music.h : the soundtrack, synthesised live.

   A port of the browser build's PART 0c: an exploring track per floor and
   a boss-fight track in the same key, crossfaded, plus one-shot stings and
   the sound effects for every attack and hit.
   Nothing is loaded from disk - every note is made by a small software
   synthesiser (music.c) mixing into one stereo audio port.

   The synth core is free of any Vita call, so the host harness can render
   it to a WAV and check it (tests/music_test.c, part of `make test`).
   ========================================================== */
#ifndef EMBERDEEP_MUSIC_H
#define EMBERDEEP_MUSIC_H

#define MUSIC_RATE 48000

enum { MUS_OFF, MUS_EXPLORE, MUS_BOSS };
enum { STING_BOSS, STING_VICTORY, STING_DEATH };

/* Control - safe to call from the game thread every frame; each call only
   queues a change for the audio thread, and repeats of the current value
   are dropped. */
void  music_set_mode(int mode);
void  music_set_floor(int depth);
void  music_set_rage(float r);        /* 0..1: how far the boss is worn down */
void  music_sting(int kind);
void  music_set_volume(float v);      /* 0..1 */
float music_volume(void);

/* Sound effects: one of the SFX_ ids from sfx_bank.h (the browser's
   SFX_BANK), at gain 0..1, on their own level beside the music's. */
void  music_sfx(int id, float gain);
void  music_set_sfx_volume(float v);  /* 0..1 */
float music_sfx_volume(void);

/* Synth core: render `frames` stereo frames (interleaved L/R) from the
   current state. Called by the audio thread on the Vita, by the harness
   on the host. */
void  music_render(short *out, int frames);
void  music_reset(void);              /* back to silence, as at start-up */

#ifndef MUSIC_HOST_HARNESS
int   music_init(void);      /* opens the audio port and starts the thread; 0 on failure */
void  music_shutdown(void);
#endif

#endif
