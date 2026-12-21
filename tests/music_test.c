/* Host harness for the soundtrack: renders the synth in music.c through a
   scripted run (explore a floor, a boss fight that wears the boss down, the
   kill, back to exploring) for each floor, and checks the output is sane:
   no NaNs, nothing pinned at full scale, the fight louder than the
   exploring, and the exploring back afterwards. Also reports how much of
   one core the synth needs here.

   Built with -DMUSIC_HOST_HARNESS, which leaves out the Vita audio port.
   Pass a directory to also write each floor's render as a WAV. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "music.h"
#include "sfx_bank.h"

#define SECS 56
static short sBuf[MUSIC_RATE * SECS * 2];

static void write_wav(const char *path, const short *pcm, int frames) {
    FILE *f = fopen(path, "wb");
    unsigned int n = (unsigned int)frames * 4u, v;
    unsigned short s;
    if (!f) return;
    fwrite("RIFF", 1, 4, f); v = 36 + n; fwrite(&v, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f); v = 16; fwrite(&v, 4, 1, f);
    s = 1; fwrite(&s, 2, 1, f); s = 2; fwrite(&s, 2, 1, f);
    v = MUSIC_RATE; fwrite(&v, 4, 1, f); v = MUSIC_RATE * 4; fwrite(&v, 4, 1, f);
    s = 4; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&n, 4, 1, f);
    fwrite(pcm, 2, (size_t)frames * 2, f);
    fclose(f);
}
static double rms(const short *pcm, int from, int to) {
    double sq = 0;
    int i;
    for (i = from; i < to; i++) { double x = pcm[i * 2] / 32768.0; sq += x * x; }
    return sqrt(sq / (to - from));
}

int main(int argc, char **argv) {
    int floor, fail = 0;
    for (floor = 0; floor < 3; floor++) {
        int sec, pinned = 0, i;
        double ex, bo, back, quiet;
        clock_t c0;
        double cpu;
        music_reset();
        c0 = clock();
        for (sec = 0; sec < SECS; sec++) {
            if (sec == 0)  { music_set_floor(floor); music_set_mode(MUS_EXPLORE); }
            if (sec == 22) { music_set_mode(MUS_BOSS); music_sting(STING_BOSS); }
            if (sec == 32) music_set_rage(0.6f);
            if (sec == 44) { music_sting(STING_VICTORY); music_set_mode(MUS_EXPLORE); }
            /* render in game-sized slices, the way the audio thread does */
            for (i = 0; i < MUSIC_RATE; i += 1000)
                music_render(&sBuf[((size_t)sec * MUSIC_RATE + i) * 2], 1000);
        }
        cpu = (double)(clock() - c0) / CLOCKS_PER_SEC;
        for (i = 0; i < MUSIC_RATE * SECS * 2; i++) if (sBuf[i] >= 32767 || sBuf[i] <= -32767) pinned++;
        ex    = rms(sBuf, MUSIC_RATE * 8,  MUSIC_RATE * 20);
        bo    = rms(sBuf, MUSIC_RATE * 24, MUSIC_RATE * 42);
        back  = rms(sBuf, MUSIC_RATE * 48, MUSIC_RATE * 55);
        quiet = rms(sBuf, 0, MUSIC_RATE / 20);
        printf("floor %d: explore rms %.3f  boss rms %.3f  after rms %.3f  "
               "pinned %d  synth %.1f%% of a core here\n",
               floor, ex, bo, back, pinned, cpu / SECS * 100.0);
        if (!(ex > 0.02 && ex < 0.3))      { printf("  exploring level out of range\n"); fail = 1; }
        if (!(bo > ex * 1.2 && bo < 0.45)) { printf("  fight level out of range\n"); fail = 1; }
        if (!(back > 0.02))                { printf("  exploring did not come back\n"); fail = 1; }
        if (quiet > 0.01)                  { printf("  not silent at the start\n"); fail = 1; }
        if (pinned > 50)                   { printf("  clipping\n"); fail = 1; }
        if (argc > 1) {
            char path[512];
            snprintf(path, sizeof path, "%s/music_floor%d.wav", argv[1], floor);
            write_wav(path, sBuf, MUSIC_RATE * SECS);
        }
    }
    printf(fail ? "music: FAILED\n" : "music: passed\n");

    /* every sound effect on its own: it is heard, it doesn't clip, and it
       has died away within three seconds (boss_fall, the longest, ~2 s) */
    {
        int id, bad = 0, i;
        const int per = MUSIC_RATE * 3;
        music_reset();
        music_set_sfx_volume(1.f);
        for (id = 0; id < SFX_COUNT; id++) {
            double pk = 0, tail;
            int pinned = 0;
            music_sfx(id, 1.f);
            for (i = 0; i < per; i += 1000) music_render(&sBuf[(size_t)i * 2], 1000);
            for (i = 0; i < per * 2; i++) {
                double x = fabs(sBuf[i] / 32768.0);
                if (x > pk) pk = x;
                if (sBuf[i] >= 32767 || sBuf[i] <= -32767) pinned++;
            }
            tail = rms(sBuf, per - MUSIC_RATE / 4, per);
            if (argc > 1) {
                char path[512];
                snprintf(path, sizeof path, "%s/sfx_%02d.wav", argv[1], id);
                write_wav(path, sBuf, per);
            }
            if (argc > 2) printf("  sfx %2d peak %.3f\n", id, pk);
            if (!(pk > 0.02) || pinned || tail > 0.002) {
                printf("  sound %d: peak %.3f, %d pinned, tail rms %.4f\n", id, pk, pinned, tail);
                bad++;
            }
        }
        printf(bad ? "sound effects: %d of %d FAILED\n" : "sound effects: all %d of %d heard, clean\n",
               bad ? bad : SFX_COUNT, SFX_COUNT);
        fail |= bad != 0;
    }
    return fail;
}
