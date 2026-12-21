/* ==========================================================
   music.c : a small software synthesiser playing the soundtrack.

   A port of the browser build's PART 0c (Web Audio). The same tracks,
   keys, tempos and note choices, played through this file's own voices:
   oscillators, a state-variable filter, envelopes, a hall reverb and a
   dotted-eighth echo, mixed into one stereo stream.

   Timing is sample-exact: at the start of every block the sequencer lays
   down every step that falls inside it, so notes land on the sample their
   step begins at, however the block lines up with the beat.

   The game thread never touches the synth: it queues commands, and the
   audio thread applies them at the next block boundary.
   ========================================================== */
#include "music.h"
#define SFX_BANK_TABLE
#include "sfx_bank.h"
#include <math.h>
#include <string.h>

#ifndef MUSIC_HOST_HARNESS
#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>
#endif

#define FS        ((float)MUSIC_RATE)
#define MAX_VOICES 104             /* the soundtrack, plus room for a fight's sound effects */
#define CTRL      16               /* control-rate block, in samples */
#define TWO_PI    6.28318530717958647692f

/* ---------------- helpers ---------------- */
static float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static float hz(float m) { return 440.f * powf(2.f, (m - 69.f) / 12.f); }
static float cents(float c) { return powf(2.f, c / 1200.f); }

/* the browser's integer hash, so the generative lines pick the same notes */
static double ihash(int x, int y, int s) {
    unsigned int h = (unsigned int)x * 374761393u
                   ^ (unsigned int)y * 668265263u
                   ^ (unsigned int)s * 1274126177u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (double)(h ^ (h >> 16)) / 4294967295.0;
}
static float rnd(int a, int b, int c) { return (float)ihash(a, b, 7000 + c); }

static unsigned int sNoise = 22222u;
static float white(void) {
    sNoise ^= sNoise << 13; sNoise ^= sNoise >> 17; sNoise ^= sNoise << 5;
    return (float)(sNoise & 0xFFFFFF) / (float)0x800000 - 1.f;
}

#define SINE_N 4096
static float sSine[SINE_N + 1];
static int   sSineReady;
static float sine01(float ph) {           /* ph in [0,1) */
    float x = ph * SINE_N;
    int i = (int)x;
    float f = x - (float)i;
    return sSine[i] + (sSine[i + 1] - sSine[i]) * f;
}

/* ---------------- state-variable filter (Simper's trapezoidal SVF) ----- */
enum { F_NONE, F_LP, F_BP, F_HP };
typedef struct { float ic1, ic2, a1, a2, a3, k; int type; } Svf;
static void svf_set(Svf *f, float fc, float q) {
    float g;
    fc = clampf(fc, 20.f, FS * 0.45f);
    g = tanf(3.14159265f * fc / FS);
    f->k = 1.f / q;
    f->a1 = 1.f / (1.f + g * (g + f->k));
    f->a2 = g * f->a1;
    f->a3 = g * f->a2;
}
static float svf_run(Svf *f, float v0) {
    float v3 = v0 - f->ic2;
    float v1 = f->a1 * f->ic1 + f->a2 * v3;
    float v2 = f->ic2 + f->a2 * f->ic1 + f->a3 * v3;
    f->ic1 = 2.f * v1 - f->ic1;
    f->ic2 = 2.f * v2 - f->ic2;
    switch (f->type) {
        case F_LP: return v2;
        case F_BP: return v1 * f->k;                 /* unity at the peak, as Web Audio's */
        case F_HP: return v0 - f->k * v1 - v2;
        default:   return v0;
    }
}
/* Web Audio gives lowpass/highpass resonance in dB, bandpass as plain Q */
static float q_of_db(float db) { return powf(10.f, db / 20.f) * 0.7071f; }

/* ---------------- voices ---------------- */
enum { W_SINE, W_TRI, W_SAW, W_SQUARE, W_NOISE };
enum { T_EXPLORE, T_BOSS, T_MASTER, T_SFX, T_COUNT };

typedef struct {
    int   on;
    long long start, end;            /* absolute samples */
    int   track;
    int   nosc;
    int   wave[6];
    float ph[6], inc[6], amp[6];
    float pitchK; int pitchN;        /* exponential glide for drums */
    int   fm; float fmPh, fmInc, idx, idxTarget, idxCoef;   /* FM bell */
    float vibPh, vibInc, vibCents;   /* choir vibrato */
    float baseInc[6];
    int   ftype; Svf f; float q;
    int   fmode;                      /* 0 fixed, 1 glide to target, 2 piecewise linear */
    float fc, fcTarget, fcCoef;
    float fcPts[3]; long long fcAt[3];
    int   nform; Svf form[3]; float formGain[3];
    float env, peak, relK; int aN, hN, age;
    float vSend, eSend;
} Voice;
static Voice sV[MAX_VOICES];
static long long sNow;               /* absolute sample at the current block start */

static Voice *voice_new(long long start, float durSec, int track) {
    int i, best = -1;
    float quiet = 1e9f;
    Voice *v;
    for (i = 0; i < MAX_VOICES; i++) if (!sV[i].on) { best = i; break; }
    if (best < 0) {                  /* steal the quietest voice past its attack */
        for (i = 0; i < MAX_VOICES; i++) {
            float e = sV[i].age > sV[i].aN ? sV[i].env : 1e8f;
            if (e < quiet) { quiet = e; best = i; }
        }
    }
    v = &sV[best];
    memset(v, 0, sizeof *v);
    v->on = 1;
    v->start = start;
    v->end = start + (long long)(durSec * FS);
    v->track = track;
    v->pitchK = 1.f;
    return v;
}
static void osc_add(Voice *v, int wave, float freq, float amp, float detuneCents) {
    int n = v->nosc;
    if (n >= 6) return;
    v->wave[n] = wave;
    v->inc[n] = v->baseInc[n] = freq * cents(detuneCents) / FS;
    v->amp[n] = amp;
    v->ph[n] = 0.f;
    v->nosc = n + 1;
}
/* attack, hold at peak, then an exponential release with time constant rel/4,
   as the browser's setTargetAtTime(…, rel / 4) */
static void env_set(Voice *v, float a, float peak, float hold, float rel) {
    v->aN = (int)(a * FS); if (v->aN < 1) v->aN = 1;
    v->hN = (int)(hold * FS); if (v->hN < 0) v->hN = 0;
    v->peak = peak;
    v->relK = expf(-1.f / (rel * 0.25f * FS));
}
static void filt_set(Voice *v, int type, float fc, float q) {
    v->ftype = type; v->f.type = type; v->q = q; v->fc = v->fcTarget = fc;
    svf_set(&v->f, fc, q);
}
static void filt_glide(Voice *v, float target, float tau) {
    v->fmode = 1; v->fcTarget = target;
    v->fcCoef = expf(-(float)CTRL / (tau * FS));
}

/* ---------------- instruments (the browser's, voice for voice) ---------- */
static long long at_s(double t) { return (long long)(t + 0.5); }   /* t in samples */

static void pad(int tr, double t, float m, float dur, float vol, float cut) {
    Voice *v = voice_new(at_s(t), dur + 3.f, tr);
    float a = dur * 0.4f < 1.8f ? dur * 0.4f : 1.8f;
    osc_add(v, W_SAW, hz(m), 1.f, -9.f);
    osc_add(v, W_SAW, hz(m), 1.f, 9.f);
    filt_set(v, F_LP, cut * 0.4f, q_of_db(0.6f));
    v->fmode = 2;
    v->fcPts[0] = cut * 0.4f; v->fcAt[0] = v->start;
    v->fcPts[1] = cut;        v->fcAt[1] = v->start + (long long)(dur * 0.5f * FS);
    v->fcPts[2] = cut * 0.6f; v->fcAt[2] = v->start + (long long)(dur * FS);
    env_set(v, a, vol, dur - a, 2.4f);
    v->vSend = 0.6f;
}
static void sub(int tr, double t, float m, float dur, float vol) {
    Voice *v = voice_new(at_s(t), dur + 2.5f, tr);
    osc_add(v, W_SINE, hz(m), 1.f, 0.f);
    env_set(v, 1.2f, vol, dur - 1.2f, 1.6f);
}
static void pluck(int tr, double t, float m, float vol) {
    Voice *v = voice_new(at_s(t), 2.2f, tr);
    osc_add(v, W_TRI, hz(m), 1.f, 0.f);
    osc_add(v, W_SAW, hz(m), 0.25f, 4.f);
    filt_set(v, F_LP, 3400.f, q_of_db(1.2f));
    filt_glide(v, 700.f, 0.18f);
    env_set(v, 0.004f, vol, 0.f, 1.6f);
    v->vSend = 0.45f; v->eSend = 0.4f;
}
static void bone_note(int tr, double t, float m, float vol) {
    Voice *v = voice_new(at_s(t), 1.2f, tr);
    osc_add(v, W_SINE, hz(m), 1.f, 0.f);
    env_set(v, 0.002f, vol, 0.f, 0.7f);
    v->vSend = 0.6f; v->eSend = 0.45f;
    /* the browser runs this partial through the note's own envelope too */
    v = voice_new(at_s(t), 0.3f, tr);
    osc_add(v, W_SINE, hz(m) * 3.98f, 1.f, 0.f);
    env_set(v, 0.001f, vol * 0.5f * vol, 0.f, 0.09f);
    v->vSend = 0.6f; v->eSend = 0.45f;
}
static void bell(int tr, double t, float m, float vol) {
    Voice *v = voice_new(at_s(t), 6.f, tr);
    float f = hz(m);
    osc_add(v, W_SINE, f, 1.f, 0.f);
    v->fm = 1;
    v->fmInc = f * 1.41f / FS;
    v->idx = f * 2.2f; v->idxTarget = f * 0.2f;
    v->idxCoef = expf(-1.f / (0.6f * FS));
    env_set(v, 0.003f, vol, 0.f, 5.f);
    v->vSend = 0.9f;
}
static void drum(int tr, double t, float f0, float f1, float decay, float vol, float verb) {
    Voice *v = voice_new(at_s(t), decay + 0.2f, tr);
    osc_add(v, W_SINE, f0, 1.f, 0.f);
    v->pitchN = (int)(decay * 0.5f * FS);
    if (v->pitchN > 0) v->pitchK = powf(f1 / f0, 1.f / (float)v->pitchN);
    env_set(v, 0.002f, vol, 0.f, decay);
    v->vSend = verb;
}
static void hiss(int tr, double t, int type, float freq, float q, float decay, float vol, float verb) {
    Voice *v = voice_new(at_s(t), decay + 0.1f, tr);
    osc_add(v, W_NOISE, 0.f, 1.f, 0.f);
    filt_set(v, type, freq, type == F_BP ? q : q_of_db(q));
    env_set(v, 0.001f, vol, 0.f, decay);
    v->vSend = verb;
}
static void bass(int tr, double t, float m, float dur, float vol, float open) {
    Voice *v = voice_new(at_s(t), dur + 0.4f, tr);
    osc_add(v, W_SAW, hz(m), 1.f, 0.f);
    osc_add(v, W_SQUARE, hz(m - 12.f), 1.f, 0.f);
    filt_set(v, F_LP, 380.f + open * 1500.f, q_of_db(5.f));
    filt_glide(v, 200.f, 0.07f);
    env_set(v, 0.004f, vol, dur * 0.6f, 0.12f);
}
static void stab(int tr, double t, const float *notes, int n, float dur, float vol) {
    Voice *v = voice_new(at_s(t), dur + 1.f, tr);
    int i;
    for (i = 0; i < n; i++) {
        osc_add(v, W_SAW, hz(notes[i]), 1.f, -11.f);
        osc_add(v, W_SAW, hz(notes[i]), 1.f, 11.f);
    }
    filt_set(v, F_LP, 3200.f, q_of_db(2.f));
    filt_glide(v, 650.f, 0.09f);
    env_set(v, 0.01f, vol, dur, 0.25f);
    v->vSend = 0.3f;
}
static void choir(int tr, double t, float m, float dur, float vol) {
    Voice *v = voice_new(at_s(t), dur + 2.f, tr);
    static const float kF[3] = { 760.f, 1180.f, 2500.f }, kQ[3] = { 7.f, 8.f, 9.f };
    static const float kG[3] = { 1.f, 0.6f, 0.18f };
    int i;
    osc_add(v, W_SAW, hz(m), 1.f, -7.f);
    osc_add(v, W_SAW, hz(m), 1.f, 6.f);
    v->vibInc = 5.2f / FS * CTRL;
    v->vibCents = 9.f;
    v->nform = 3;
    for (i = 0; i < 3; i++) {
        v->form[i].type = F_BP;
        svf_set(&v->form[i], kF[i], kQ[i]);
        v->formGain[i] = kG[i];
    }
    env_set(v, 0.35f, vol, dur - 0.35f, 1.1f);
    v->vSend = 0.7f;
}

/* ---------------- the score ---------------- */
typedef struct {
    int root, bpm, boss;
    int scale[7];
    int prog[4];
    int bossProg[4][2];
    int voice;                       /* 0 pluck, 1 bone, 2 ember */
} Floor;
static const Floor kFloor[3] = {
    { 50, 66, 136, { 0, 2, 3, 5, 7, 8, 10 }, { 0, 5, 3, 4 },
      { { 0, 0 }, { 8, 1 }, { 10, 1 }, { 7, 1 } }, 0 },    /* D aeolian */
    { 52, 58, 132, { 0, 1, 3, 5, 7, 8, 10 }, { 0, 1, 5, 0 },
      { { 0, 0 }, { 1, 1 }, { 8, 1 }, { 7, 1 } }, 1 },     /* E phrygian */
    { 45, 72, 144, { 0, 2, 3, 5, 7, 8, 11 }, { 0, 5, 3, 4 },
      { { 0, 0 }, { 8, 1 }, { 1, 1 }, { 7, 1 } }, 2 }      /* A harmonic minor */
};
static int deg(const Floor *F, int d) {
    int o = (int)floor((double)d / 7.0);
    return F->root + o * 12 + F->scale[d - o * 7];
}

typedef struct {
    int on;
    long long stopAt;
    double next;                     /* absolute sample of the next step */
    int step, bar;
    float full;                      /* gain when playing */
    float from, to; long long t0, t1;/* the current fade */
} Track;
static Track sT[2];
static float sTrackGain[T_COUNT];
static int   sFloorIx, sWant;
static float sRage;
static float sEchoTime = 0.5f;

static float spb_of(int tr) {
    const Floor *F = &kFloor[sFloorIx];
    return 60.f / (float)(tr == T_EXPLORE ? F->bpm : F->boss) / 4.f;
}

static void explore_step(Track *tr, double t, float spb) {
    const Floor *F = &kFloor[sFloorIx];
    int bar = tr->bar % 8, s = tr->step, pass = tr->bar / 8;
    int chord = F->prog[bar / 2];
    float barLen = spb * 16.f;
    static const int spots[6] = { 0, 3, 6, 10, 12, 14 };
    int i, isSpot = 0;
    if (s == 0 && bar % 2 == 0) {
        float cut = F->voice == 2 ? 1400.f : (F->voice == 1 ? 800.f : 1000.f);
        pad(T_EXPLORE, t, (float)(deg(F, chord) - 12), barLen * 2.f, 0.05f, cut);
        pad(T_EXPLORE, t, (float)(deg(F, chord + 2) - 12), barLen * 2.f, 0.04f, cut);
        pad(T_EXPLORE, t, (float)(deg(F, chord + 4) - 12), barLen * 2.f, 0.035f, cut);
        sub(T_EXPLORE, t, (float)(deg(F, chord) - 24), barLen * 2.f, 0.12f);
    }
    if (s == 0 && bar % 4 == 0 && pass % 2 == (bar == 0 ? 0 : 1))
        bell(T_EXPLORE, t + spb * 2.f * FS, (float)deg(F, chord + 7), 0.05f);
    for (i = 0; i < 6; i++) if (spots[i] == s) isSpot = 1;
    if (isSpot) {
        float chance = (s == 0 || s == 6) ? 0.75f : 0.3f;
        if (bar == 7 && s > 6) chance = 0.f;
        if (rnd(tr->bar, s, 1) < chance) {
            int strong = s == 0 || s == 6 || s == 12;
            static const int tones[3] = { 0, 2, 4 };
            int d = chord + (strong ? tones[(int)floor(rnd(tr->bar, s, 2) * 3.f)]
                                    : (int)floor(rnd(tr->bar, s, 3) * 6.f));
            float m = (float)deg(F, d + 7);
            float vol = 0.07f + rnd(tr->bar, s, 4) * 0.04f;
            if (F->voice == 1) bone_note(T_EXPLORE, t, m, vol * 1.6f);
            else pluck(T_EXPLORE, t, m, vol);
        }
    }
    if (F->voice == 2 && (s == 0 || s == 3))
        drum(T_EXPLORE, t, 90.f, 42.f, 0.45f, s == 0 ? 0.32f : 0.2f, 0.15f);
    if (F->voice == 1 && s == 8 && rnd(tr->bar, s, 5) < 0.35f) {
        int k;
        for (k = 0; k < 4; k++)
            hiss(T_EXPLORE, t + k * spb * 0.5f * FS, F_BP, 2600.f + k * 300.f, 4.f, 0.05f, 0.05f, 0.4f);
    }
}

static void boss_step(Track *tr, double t, float spb) {
    const Floor *F = &kFloor[sFloorIx];
    int bar = tr->bar % 4, s = tr->step, pass = tr->bar / 4;
    int root = F->root + F->bossProg[bar][0];
    int third = F->bossProg[bar][1] ? 4 : 3;
    int hot = sRage > 0.5f;
    static const int oct[16] = { 0, 0, 12, 0, 0, 12, 0, 0, 0, 0, 12, 0, 0, 12, 0, 12 };

    if (s == 0 || s == 3 || s == 8 || s == 10 || (hot && s == 14))
        drum(T_BOSS, t, 165.f, 44.f, 0.32f, 0.9f, 0.05f);
    if (s == 4 || s == 12) {
        hiss(T_BOSS, t, F_BP, 1900.f, 0.8f, 0.17f, 0.42f, 0.25f);
        drum(T_BOSS, t, 220.f, 160.f, 0.1f, 0.28f, 0.2f);
    }
    if (hot && s == 15) hiss(T_BOSS, t, F_BP, 2100.f, 0.8f, 0.08f, 0.16f, 0.1f);
    if (s % 2 == 0 || hot)
        hiss(T_BOSS, t, F_HP, 7200.f, 0.7f, s == 14 ? 0.22f : 0.035f, s % 4 == 2 ? 0.16f : 0.09f, 0.f);
    if (bar == 3 && pass % 2 == 1 && s >= 12) {
        static const float tom[4] = { 200.f, 165.f, 135.f, 105.f };
        drum(T_BOSS, t, tom[s - 12], 70.f, 0.3f, 0.55f, 0.2f);
    }
    bass(T_BOSS, t, (float)(root - 12 + oct[s]), spb * 0.75f, 0.2f, sRage);
    if (s == 0 || s == 6 || s == 10) {
        float notes[3];
        notes[0] = (float)(root + 12); notes[1] = (float)(root + 12 + third); notes[2] = (float)(root + 19);
        stab(T_BOSS, t, notes, 3, s == 0 ? spb * 3.f : spb * 1.2f, s == 0 ? 0.075f : 0.055f);
    }
    if (pass >= 1 && s == 0) {
        static const int line[4] = { 7, 8, 10, 11 };
        choir(T_BOSS, t, (float)(F->root + 12 + line[bar]), spb * 15.f, 0.11f);
        if (sRage > 0.25f) choir(T_BOSS, t, (float)(F->root + line[bar]), spb * 15.f, 0.07f);
    }
}

static void sting_play(int kind) {
    const Floor *F = &kFloor[sFloorIx];
    double t = (double)sNow + 0.03 * FS;
    int i;
    if (kind == STING_BOSS) {
        static const int iv[4] = { 0, 7, 12, 15 };
        drum(T_MASTER, t, 120.f, 30.f, 1.2f, 0.9f, 0.4f);
        hiss(T_MASTER, t, F_HP, 3500.f, 0.5f, 1.6f, 0.22f, 0.6f);
        for (i = 0; i < 4; i++) choir(T_MASTER, t, (float)(F->root + iv[i]), 1.4f, 0.06f);
    } else if (kind == STING_VICTORY) {
        static const int iv[4] = { 0, 4, 7, 12 };
        for (i = 0; i < 4; i++) {
            float n = (float)(F->root + 12 + iv[i]);
            stab(T_MASTER, t + i * 0.12 * FS, &n, 1, 1.6f - i * 0.12f, 0.06f);
        }
        bell(T_MASTER, t + 0.5 * FS, (float)(F->root + 24), 0.08f);
    } else if (kind == STING_DEATH) {
        static const int iv[3] = { 0, 3, 7 };
        for (i = 0; i < 3; i++) pad(T_MASTER, t, (float)(F->root - 12 + iv[i]), 2.5f, 0.06f, 700.f);
        drum(T_MASTER, t, 90.f, 30.f, 1.6f, 0.7f, 0.5f);
    }
}

/* ---------------- sound effects ---------------- */
/* one layer of a sound from the browser's SFX_BANK (sfx_bank.h is generated
   from it): an oscillator or noise with a pitch slide, a filter sweep and an
   envelope, voice for voice what the browser's sfxLayer() builds */
static void sfx_layer(const float *L, long long t, float pm, float gain) {
    static const int kWave[4] = { W_SINE, W_TRI, W_SAW, W_SQUARE };
    int wave = (int)L[1], ft = (int)L[5];
    float a = L[10], h = L[11], r = L[12];
    Voice *v = voice_new(t + (long long)(L[0] * FS + 0.5f), a + h + r * 1.25f + 0.05f, T_SFX);
    if (wave == 4) {
        osc_add(v, W_NOISE, 0.f, 1.f, 0.f);
    } else {
        osc_add(v, kWave[wave & 3], L[2] * pm, 1.f, 0.f);
        if (L[4] > 0.f && L[3] != L[2] && L[2] > 0.f) {     /* exponential slide, as the browser's ramp */
            v->pitchN = (int)(L[4] * FS);
            if (v->pitchN > 0) v->pitchK = powf(L[3] / L[2], 1.f / (float)v->pitchN);
        }
    }
    if (ft) {
        filt_set(v, ft, L[6] * pm, ft == F_BP ? L[9] : q_of_db(L[9]));
        if (L[8] > 0.f && L[7] != L[6]) filt_glide(v, L[7] * pm, L[8]);
    }
    env_set(v, a, L[13] * gain, h, r);
}
/* the same sound can't restack more often than this, so a whirlwind through
   a crowd is one big hit rather than ten at once */
#define SFX_GAP ((long long)(0.045f * FS))
static long long sSfxLast[SFX_COUNT];
static float sSfxLevel, sSfxNow;
static void sfx_play(int id, float gain) {
    int i;
    float pm, g;
    if (id < 0 || id >= SFX_COUNT || sSfxLevel <= 0.f) return;
    if (sNow - sSfxLast[id] < SFX_GAP) return;
    sSfxLast[id] = sNow;
    pm = 1.f + white() * kSfx[id].var;
    g = gain * (1.f + white() * 0.1f);
    for (i = 0; i < kSfx[id].count; i++)
        sfx_layer(kSfxLayer[kSfx[id].first + i], sNow + (long long)(0.005f * FS), pm, g);
}

/* ---------------- transport ---------------- */
static float level_at(const Track *tr, long long t) {
    if (t >= tr->t1) return tr->to;
    if (t <= tr->t0) return tr->from;
    return tr->from + (tr->to - tr->from) * (float)(t - tr->t0) / (float)(tr->t1 - tr->t0);
}
static void fade_to(Track *tr, float target, float sec) {
    tr->from = level_at(tr, sNow);
    tr->to = target;
    tr->t0 = sNow;
    tr->t1 = sNow + (long long)(sec * FS);
}
static void track_start(Track *tr, float fadeIn) {
    if (!tr->on) {
        tr->on = 1; tr->step = 0; tr->bar = 0;
        tr->next = (double)sNow + 0.06 * FS;
    }
    tr->stopAt = 0;
    fade_to(tr, tr->full, fadeIn);
}
static void track_stop(Track *tr, float fadeOut) {
    if (!tr->on) return;
    fade_to(tr, 0.f, fadeOut);
    tr->stopAt = sNow + (long long)((fadeOut + 0.05f) * FS);
}
static void apply(void) {
    Track *ex = &sT[T_EXPLORE], *bo = &sT[T_BOSS];
    if (sWant == MUS_EXPLORE) { track_stop(bo, 2.5f); track_start(ex, 3.0f); }
    else if (sWant == MUS_BOSS) { track_stop(ex, 0.6f); track_start(bo, 0.35f); }
    else { track_stop(ex, 2.5f); track_stop(bo, 2.5f); }
}
static void pump(int frames) {
    long long end = sNow + frames;
    int k;
    for (k = 0; k < 2; k++) {
        Track *tr = &sT[k];
        float spb;
        if (!tr->on) continue;
        if (tr->stopAt && sNow >= tr->stopAt) { tr->on = 0; tr->stopAt = 0; continue; }
        spb = spb_of(k);
        if (k == T_EXPLORE) sEchoTime = spb * 3.f;
        while (tr->next < (double)end) {
            if (k == T_EXPLORE) explore_step(tr, tr->next, spb);
            else boss_step(tr, tr->next, spb);
            tr->next += (double)spb * FS;
            if (++tr->step >= 16) { tr->step = 0; tr->bar++; }
        }
    }
}

/* ---------------- effects ---------------- */
/* a Schroeder/Freeverb-style hall: four damped combs and two allpasses per
   side, with slightly different lengths left and right for width */
#define REVERB_GAIN 0.12f            /* brings the hall level in line with the browser's */
#define NCOMB 4
#define NALL  2
static const int kCombLen[2][NCOMB] = { { 1557, 1617, 1491, 1422 }, { 1580, 1640, 1514, 1445 } };
static const int kAllLen[2][NALL]  = { { 556, 441 }, { 579, 464 } };
static float sCombBuf[2][NCOMB][1700], sCombLp[2][NCOMB];
static int   sCombPos[2][NCOMB];
static float sAllBuf[2][NALL][600];
static int   sAllPos[2][NALL];
#define ECHO_MAX (MUSIC_RATE * 2)
static float sEcho[ECHO_MAX], sEchoLp;
static int   sEchoPos;
static float sCompEnv;

static float reverb(int ch, float in) {
    float out = 0.f;
    int i;
    for (i = 0; i < NCOMB; i++) {
        float *b = sCombBuf[ch][i];
        int p = sCombPos[ch][i];
        float y = b[p];
        sCombLp[ch][i] = y * 0.6f + sCombLp[ch][i] * 0.4f;          /* damping */
        b[p] = in + sCombLp[ch][i] * 0.88f;
        if (++p >= kCombLen[ch][i]) p = 0;
        sCombPos[ch][i] = p;
        out += y;
    }
    for (i = 0; i < NALL; i++) {
        float *b = sAllBuf[ch][i];
        int p = sAllPos[ch][i];
        float y = b[p];
        b[p] = out + y * 0.5f;
        out = y - out * 0.5f;
        if (++p >= kAllLen[ch][i]) p = 0;
        sAllPos[ch][i] = p;
    }
    return out;
}

/* ---------------- commands from the game thread ---------------- */
enum { C_MODE, C_FLOOR, C_RAGE, C_STING, C_VOL, C_RESET, C_SFX, C_SFXVOL };
typedef struct { int op; float f, g; } Cmd;
#define NCMD 128
static Cmd sCmd[NCMD];
static volatile int sHead, sTail;
/* the browser's level curve (vol squared, x0.9), with make-up gain for this
   synth's slightly quieter voices */
#define LEVEL(v) ((v) * (v) * 0.9f * 1.6f)
static float sVol = 0.6f, sLevel = LEVEL(0.6f), sLevelNow;
/* the effects follow the browser's curve with no make-up: they are dry, and
   their voices come out at the browser's level */
#define SFX_LEVEL(v) ((v) * (v) * 0.9f)
static float sSfxVol = 0.7f;

static void push_cmd2(int op, float f, float g) {
    int h = sHead, n = (h + 1) % NCMD;
    if (n == sTail) return;                       /* full: drop, the next frame resends */
    sCmd[h].op = op; sCmd[h].f = f; sCmd[h].g = g;
    __sync_synchronize();
    sHead = n;
}
static void push_cmd(int op, float f) { push_cmd2(op, f, 0.f); }
static void drain_cmds(void) {
    while (sTail != sHead) {
        Cmd c;
        __sync_synchronize();
        c = sCmd[sTail];
        sTail = (sTail + 1) % NCMD;
        switch (c.op) {
            case C_MODE:
                if ((int)c.f != sWant) { sWant = (int)c.f; if (sWant == MUS_BOSS) sRage = 0.f; apply(); }
                break;
            case C_FLOOR: {
                int i = (int)c.f;
                if (i < 0) i = 0;
                if (i > 2) i = 2;
                if (i == sFloorIx) break;
                sFloorIx = i;
                /* restart the exploring track in the new key, not mid-phrase */
                if (sT[T_EXPLORE].on) {
                    Track *ex = &sT[T_EXPLORE];
                    ex->on = 0;
                    ex->from = ex->to = 0.f; ex->t0 = ex->t1 = sNow;
                }
                apply();
                break;
            }
            case C_RAGE:  sRage = clampf(c.f, 0.f, 1.f); break;
            case C_STING: sting_play((int)c.f); break;
            case C_VOL:   sLevel = LEVEL(c.f); break;
            case C_RESET: music_reset(); break;
            case C_SFX:    sfx_play((int)c.f, c.g); break;
            case C_SFXVOL: sSfxLevel = SFX_LEVEL(c.f); break;
            default: break;
        }
    }
}

/* game-thread copies, so repeated calls cost nothing (reset with the synth,
   which only happens before the audio thread starts, or in the harness) */
static int sSentMode = -1, sSentFloor = -1, sSentRage = -1;
void music_set_mode(int mode)   { if (mode != sSentMode) { sSentMode = mode; push_cmd(C_MODE, (float)mode); } }
void music_set_floor(int depth) { if (depth != sSentFloor) { sSentFloor = depth; push_cmd(C_FLOOR, (float)depth); } }
void music_set_rage(float r) {
    int q = (int)(clampf(r, 0.f, 1.f) * 100.f);
    if (q != sSentRage) { sSentRage = q; push_cmd(C_RAGE, (float)q / 100.f); }
}
void music_sting(int kind)      { push_cmd(C_STING, (float)kind); }
void music_set_volume(float v)  { sVol = clampf(v, 0.f, 1.f); push_cmd(C_VOL, sVol); }
float music_volume(void)        { return sVol; }
void music_sfx(int id, float gain) {
    if (sSfxVol <= 0.f) return;
    push_cmd2(C_SFX, (float)id, clampf(gain, 0.f, 1.5f));
}
void music_set_sfx_volume(float v) { sSfxVol = clampf(v, 0.f, 1.f); push_cmd(C_SFXVOL, sSfxVol); }
float music_sfx_volume(void)    { return sSfxVol; }

void music_reset(void) {
    int i;
    memset(sV, 0, sizeof sV);
    memset(sT, 0, sizeof sT);
    memset(sCombBuf, 0, sizeof sCombBuf); memset(sCombLp, 0, sizeof sCombLp);
    memset(sCombPos, 0, sizeof sCombPos); memset(sAllBuf, 0, sizeof sAllBuf);
    memset(sAllPos, 0, sizeof sAllPos); memset(sEcho, 0, sizeof sEcho);
    sEchoPos = 0; sEchoLp = 0.f; sCompEnv = 0.f;
    sT[T_EXPLORE].full = 1.6f;      /* the quiet track sits a little under the fight */
    sT[T_BOSS].full = 1.f;
    sWant = MUS_OFF; sFloorIx = 0; sRage = 0.f;
    sTrackGain[T_EXPLORE] = sTrackGain[T_BOSS] = 0.f; sTrackGain[T_MASTER] = 1.f;
    sTrackGain[T_SFX] = 0.f;
    sNow = 0;
    for (i = 0; i < SFX_COUNT; i++) sSfxLast[i] = -(1LL << 40);
    sSfxLevel = SFX_LEVEL(sSfxVol);
    sSfxNow = sSfxLevel;
    sHead = sTail = 0;
    sSentMode = sSentFloor = sSentRage = -1;
    if (!sSineReady) {
        for (i = 0; i <= SINE_N; i++) sSine[i] = sinf(TWO_PI * (float)i / SINE_N);
        sSineReady = 1;
    }
}

/* ---------------- render ---------------- */
static void voice_control(Voice *v) {
    int i;
    if (v->ftype && v->fmode == 1) {
        v->fc = v->fcTarget + (v->fc - v->fcTarget) * v->fcCoef;
        svf_set(&v->f, v->fc, v->q);
    }
    if (v->vibCents > 0.f) {
        float m;
        v->vibPh += v->vibInc;
        if (v->vibPh >= 1.f) v->vibPh -= 1.f;
        m = cents(v->vibCents * sine01(v->vibPh));
        for (i = 0; i < v->nosc; i++) v->inc[i] = v->baseInc[i] * m;
    }
}
static float pad_cutoff(const Voice *v, long long t) {
    if (t <= v->fcAt[0]) return v->fcPts[0];
    if (t <= v->fcAt[1])
        return v->fcPts[0] + (v->fcPts[1] - v->fcPts[0]) * (float)(t - v->fcAt[0]) / (float)(v->fcAt[1] - v->fcAt[0] + 1);
    if (t <= v->fcAt[2])
        return v->fcPts[1] + (v->fcPts[2] - v->fcPts[1]) * (float)(t - v->fcAt[1]) / (float)(v->fcAt[2] - v->fcAt[1] + 1);
    return v->fcPts[2];
}

static float polyblep(float t, float dt) {
    if (t < dt) { t /= dt; return t + t - t * t - 1.f; }
    if (t > 1.f - dt) { t = (t - 1.f) / dt; return t * t + t + t + 1.f; }
    return 0.f;
}

static float sMixL[1024], sMixR[1024], sVerbIn[1024], sEchoIn[1024], sBus[T_COUNT][1024];

static void render_block(int n) {
    int i, vi, k;
    memset(sBus, 0, sizeof(float) * T_COUNT * 1024);
    memset(sVerbIn, 0, sizeof(float) * (size_t)n);
    memset(sEchoIn, 0, sizeof(float) * (size_t)n);

    for (vi = 0; vi < MAX_VOICES; vi++) {
        Voice *v = &sV[vi];
        float *bus;
        if (!v->on) continue;
        if (v->start >= sNow + n) continue;               /* not yet */
        bus = sBus[v->track];
        for (i = 0; i < n; i++) {
            long long t = sNow + i;
            float s = 0.f, e;
            if (t < v->start) continue;
            if (t >= v->end) { v->on = 0; break; }
            if ((v->age & (CTRL - 1)) == 0) {
                voice_control(v);
                if (v->fmode == 2) svf_set(&v->f, pad_cutoff(v, t), v->q);
            }
            if (v->pitchN > 0) {
                for (k = 0; k < v->nosc; k++) v->inc[k] *= v->pitchK;
                v->pitchN--;
            }
            for (k = 0; k < v->nosc; k++) {
                float p = v->ph[k], dt = v->inc[k], o;
                switch (v->wave[k]) {
                    case W_SINE:   o = sine01(p); break;
                    case W_TRI:    o = p < 0.5f ? 4.f * p - 1.f : 3.f - 4.f * p; break;
                    case W_SAW:    o = 2.f * p - 1.f - polyblep(p, dt); break;
                    case W_SQUARE: {
                        float q = p + 0.5f; if (q >= 1.f) q -= 1.f;
                        o = (p < 0.5f ? 1.f : -1.f) + polyblep(p, dt) - polyblep(q, dt);
                        break;
                    }
                    default:       o = white(); break;
                }
                s += o * v->amp[k];
                if (v->fm) {
                    float mod = sine01(v->fmPh) * v->idx;
                    v->fmPh += v->fmInc; if (v->fmPh >= 1.f) v->fmPh -= 1.f;
                    v->idx = v->idxTarget + (v->idx - v->idxTarget) * v->idxCoef;
                    p += (v->inc[k] * FS + mod) / FS;
                } else {
                    p += dt;
                }
                while (p >= 1.f) p -= 1.f;
                while (p < 0.f) p += 1.f;
                v->ph[k] = p;
            }
            if (v->ftype) s = svf_run(&v->f, s);
            if (v->nform) {
                float f = 0.f;
                for (k = 0; k < v->nform; k++) f += svf_run(&v->form[k], s) * v->formGain[k];
                s = f;
            }
            if (v->age < v->aN) v->env = v->peak * (float)(v->age + 1) / (float)v->aN;
            else if (v->age < v->aN + v->hN) v->env = v->peak;
            else {
                v->env *= v->relK;
                if (v->env < 1e-5f) { v->on = 0; break; }
            }
            v->age++;
            e = s * v->env;
            bus[i] += e;
            if (v->vSend > 0.f) sVerbIn[i] += e * v->vSend * sTrackGain[v->track];
            if (v->eSend > 0.f) sEchoIn[i] += e * v->eSend * sTrackGain[v->track];
        }
    }

    for (i = 0; i < n; i++) {
        long long t = sNow + i;
        float g0 = sT[T_EXPLORE].on || sT[T_EXPLORE].to > 0.f ? level_at(&sT[T_EXPLORE], t) : 0.f;
        float g1 = sT[T_BOSS].on || sT[T_BOSS].to > 0.f ? level_at(&sT[T_BOSS], t) : 0.f;
        float dry = sBus[T_EXPLORE][i] * g0 + sBus[T_BOSS][i] * g1 + sBus[T_MASTER][i];
        float ev, ein, l, r, x, a;
        int d = (int)(sEchoTime * FS), rp;
        sTrackGain[T_EXPLORE] = g0; sTrackGain[T_BOSS] = g1; sTrackGain[T_MASTER] = 1.f;
        sTrackGain[T_SFX] = 0.f;

        /* echo: dotted-eighth delay with a darkening feedback loop */
        if (d < 1) d = 1;
        if (d >= ECHO_MAX) d = ECHO_MAX - 1;
        rp = sEchoPos - d; if (rp < 0) rp += ECHO_MAX;
        ev = sEcho[rp];
        sEchoLp += (ev - sEchoLp) * 0.25f;           /* ~2.2 kHz */
        sEcho[sEchoPos] = sEchoIn[i] + sEchoLp * 0.32f;
        if (++sEchoPos >= ECHO_MAX) sEchoPos = 0;

        ein = (sVerbIn[i] + sEchoLp) * 0.55f * REVERB_GAIN;
        l = dry + sEchoLp + reverb(0, ein);
        r = dry + sEchoLp + reverb(1, ein);

        /* master: volume, a gentle compressor, then a soft ceiling */
        sLevelNow += (sLevel - sLevelNow) * 0.002f;
        l *= sLevelNow; r *= sLevelNow;
        /* the sound effects join after the music's level, dry, on their own */
        sSfxNow += (sSfxLevel - sSfxNow) * 0.002f;
        l += sBus[T_SFX][i] * sSfxNow;
        r += sBus[T_SFX][i] * sSfxNow;
        x = fabsf(l) > fabsf(r) ? fabsf(l) : fabsf(r);
        a = x > sCompEnv ? 0.02f : 0.0001f;
        sCompEnv += (x - sCompEnv) * a;
        if (sCompEnv > 0.32f) {
            float gr = (0.32f + (sCompEnv - 0.32f) * 0.33f) / sCompEnv;
            l *= gr; r *= gr;
        }
        l = clampf(l, -1.5f, 1.5f); r = clampf(r, -1.5f, 1.5f);
        sMixL[i] = l - l * l * l * (4.f / 27.f);
        sMixR[i] = r - r * r * r * (4.f / 27.f);
    }
}

void music_render(short *out, int frames) {
    int done = 0;
    if (!sSineReady) music_reset();
    while (done < frames) {
        int n = frames - done, i;
        if (n > 512) n = 512;
        drain_cmds();
        pump(n);
        render_block(n);
        for (i = 0; i < n; i++) {
            float l = clampf(sMixL[i], -1.f, 1.f), r = clampf(sMixR[i], -1.f, 1.f);
            out[(done + i) * 2]     = (short)(l * 32767.f);
            out[(done + i) * 2 + 1] = (short)(r * 32767.f);
        }
        sNow += n;
        done += n;
    }
}

/* ---------------- the Vita side: one port, one thread ---------------- */
#ifndef MUSIC_HOST_HARNESS
#define GRAIN 1024
static volatile int sRun;
static SceUID sThread = -1;
static int sPort = -1;
static short sOut[2][GRAIN * 2];

static int audio_thread(SceSize args, void *argp) {
    int b = 0;
    (void)args; (void)argp;
    while (sRun) {
        music_render(sOut[b], GRAIN);
        sceAudioOutOutput(sPort, sOut[b]);
        b ^= 1;
    }
    return 0;
}

int music_init(void) {
    int vol[2];
    music_reset();
    sPort = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, GRAIN, MUSIC_RATE,
                                SCE_AUDIO_OUT_MODE_STEREO);
    if (sPort < 0) return 0;
    vol[0] = vol[1] = 32768;                      /* 0 dB; the mix sets the level */
    sceAudioOutSetVolume(sPort, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);
    sRun = 1;
    sThread = sceKernelCreateThread("emberdeep_music", audio_thread, 0x10000100, 0x10000, 0, 0, NULL);
    if (sThread < 0) {
        sRun = 0;
        sceAudioOutReleasePort(sPort);
        sPort = -1;
        return 0;
    }
    sceKernelStartThread(sThread, 0, NULL);
    return 1;
}

void music_shutdown(void) {
    if (sThread >= 0) {
        sRun = 0;
        sceKernelWaitThreadEnd(sThread, NULL, NULL);
        sceKernelDeleteThread(sThread);
        sThread = -1;
    }
    if (sPort >= 0) { sceAudioOutReleasePort(sPort); sPort = -1; }
}
#endif
