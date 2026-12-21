/* ==========================================================
   main.c : Vita entry point, input and the frame loop.
   ========================================================== */
#include "game.h"
#include "save.h"
#include "music.h"
#include "sfx_bank.h"
#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/rtc.h>

/* ---------------- RNG (declared in game.h, used by dungeon/actors) ------- */
static unsigned int sRng = 2463534242u;
static unsigned int xr(void) {
    sRng ^= sRng << 13; sRng ^= sRng >> 17; sRng ^= sRng << 5;
    return sRng;
}
float rnd01(void)            { return (float)(xr() & 0xFFFFFF) / (float)0x1000000; }
float rndr(float a, float b) { return a + rnd01() * (b - a); }
int   rndi(int a, int b)     { if (b < a) { int t = a; a = b; b = t; } 
                               return a + (int)(rnd01() * (float)(b - a + 1)); }

/* ---------------- input ---------------- */
#define STICK_DEAD 32

static void read_input(Input *in, SceCtrlData *pad, SceCtrlData *prev) {
    float lx = ((float)pad->lx - 128.f), ly = ((float)pad->ly - 128.f);
    unsigned int pressed = pad->buttons & ~prev->buttons;

    if (lx > -STICK_DEAD && lx < STICK_DEAD) lx = 0.f;
    if (ly > -STICK_DEAD && ly < STICK_DEAD) ly = 0.f;

    /* screen-right is +x; pushing the stick up walks away from the camera */
    in->mx = lx / 110.f;
    in->mz = ly / 110.f;
    if (in->mx < -1.f) in->mx = -1.f;
    if (in->mx >  1.f) in->mx =  1.f;
    if (in->mz < -1.f) in->mz = -1.f;
    if (in->mz >  1.f) in->mz =  1.f;

    /* d-pad walks too, for anyone whose stick has drifted */
    if (pad->buttons & SCE_CTRL_LEFT)  in->mx = -1.f;
    if (pad->buttons & SCE_CTRL_RIGHT) in->mx =  1.f;
    if (pad->buttons & SCE_CTRL_UP)    in->mz = -1.f;
    if (pad->buttons & SCE_CTRL_DOWN)  in->mz =  1.f;

    in->b[0] = (pressed & SCE_CTRL_CROSS)    ? 1 : 0;
    in->b[1] = (pressed & SCE_CTRL_SQUARE)   ? 1 : 0;
    in->b[2] = (pressed & SCE_CTRL_TRIANGLE) ? 1 : 0;
    in->b[3] = (pressed & SCE_CTRL_CIRCLE)   ? 1 : 0;
    in->start = (pressed & SCE_CTRL_START)   ? 1 : 0;
}

/* ---------------- menu ---------------- */
static void menu_input(const Input *in, SceCtrlData *pad, SceCtrlData *prev) {
    unsigned int pressed = pad->buttons & ~prev->buttons;
    if (pressed & SCE_CTRL_UP)   G.classPick = (G.classPick + CLS_COUNT - 1) % CLS_COUNT;
    if (pressed & SCE_CTRL_DOWN) G.classPick = (G.classPick + 1) % CLS_COUNT;
    /* triangle picks up a saved run rather than sitting in the class list,
       which keeps the class selection indexing untouched */
    if (in->b[2] && sv_exists() && sv_load()) return;
    if (in->b[0]) ac_start_run(G.classPick);
}

/* ---------------- music ---------------- */
/* the pause menu's music setting steps through these, then wraps */
static const float kMusicSteps[4] = { 0.85f, 0.6f, 0.35f, 0.f };
static int next_step(float v) {
    int i, best = 0;
    for (i = 1; i < 4; i++)
        if (fabsf(kMusicSteps[i] - v) < fabsf(kMusicSteps[best] - v)) best = i;
    return (best + 1) % 4;
}
static void music_cycle(void)   { music_set_volume(kMusicSteps[next_step(music_volume())]); }
/* the effects step the same way, and play a swing so the new level is heard */
static void effects_cycle(void) {
    music_set_sfx_volume(kMusicSteps[next_step(music_sfx_volume())]);
    music_sfx(SFX_SWING, 1.f);
}

/* every sound the fight asked for this frame goes to the synth */
static void sounds_follow(void) {
    int id;
    float gain;
    while (ac_pop_sound(&id, &gain)) music_sfx(id, gain);
}

/* Follow the game: the floor's exploring track, the boss track while a boss
   is up, a sting when one appears or falls and when the player dies, and
   silence on the menus - the same cues the browser build uses. */
static void music_follow(float dt) {
    static int lastBoss = -1, lastState = ST_CLASS;
    static float backTo;     /* after a kill, the fight track plays on briefly */
    int inRun = (G.state == ST_PLAY || G.state == ST_PAUSE);
    int boss = inRun ? G.bossIdx : -1;

    if (inRun) {
        music_set_floor(G.depth);
        if (boss >= 0) {
            const Enemy *b = &G.en[boss];
            if (lastBoss < 0) music_sting(STING_BOSS);
            music_set_mode(MUS_BOSS);
            if (b->hpMax > 0.f) music_set_rage(1.f - b->hp / b->hpMax);
            backTo = 0.f;
        } else {
            if (lastBoss >= 0) { music_sting(STING_VICTORY); backTo = 1.4f; }
            if (backTo > 0.f) {
                backTo -= dt;
                if (backTo <= 0.f) music_set_mode(MUS_EXPLORE);
            } else {
                music_set_mode(MUS_EXPLORE);
            }
        }
    } else {
        if (G.state == ST_DEAD && lastState != ST_DEAD) music_sting(STING_DEATH);
        if (G.state == ST_WIN && lastBoss >= 0) music_sting(STING_VICTORY);
        music_set_mode(MUS_OFF);
        backTo = 0.f;
    }
    /* the frame the final boss dies the state is already ST_WIN, which is
       why the branch above reads lastBoss from the last in-run frame */
    lastBoss = boss;
    lastState = G.state;
}

/* ---------------- pause ---------------- */
static void pause_input(const Input *in, SceCtrlData *pad, SceCtrlData *prev) {
    unsigned int pressed = pad->buttons & ~prev->buttons;

    if (pressed & SCE_CTRL_UP)
        G.pausePick = (G.pausePick + PAUSE_COUNT - 1) % PAUSE_COUNT;
    if (pressed & SCE_CTRL_DOWN)
        G.pausePick = (G.pausePick + 1) % PAUSE_COUNT;

    /* circle backs out, the way start toggled in */
    if (in->b[3] || in->start) { G.state = ST_PLAY; G.pauseNote = 0; return; }

    if (!in->b[0]) return;
    switch (G.pausePick) {
        case PAUSE_RESUME:
            G.state = ST_PLAY;
            G.pauseNote = 0;
            break;
        case PAUSE_SAVE:
            G.pauseNote = sv_save() ? "RUN SAVED" : "SAVE FAILED";
            break;
        case PAUSE_MUSIC:
            music_cycle();
            G.pauseNote = 0;
            break;
        case PAUSE_EFFECTS:
            effects_cycle();
            G.pauseNote = 0;
            break;
        case PAUSE_QUIT:
            /* abandon the run and go back to the class screen; the saved
               file is left alone so it can still be picked up there */
            G.state = ST_CLASS;
            G.pauseNote = 0;
            break;
        default: break;
    }
}

int main(void) {
    SceCtrlData pad, prev;
    SceRtcTick now, last;
    int i;

    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    memset(&pad, 0, sizeof pad);
    memset(&prev, 0, sizeof prev);

    if (!rd_init()) {
        sceKernelExitProcess(0);
        return 0;
    }
    music_init();            /* the game runs on in silence if audio will not open */

    memset(&G, 0, sizeof G);
    G.state = ST_CLASS;
    G.classPick = 0;

    sceRtcGetCurrentTick(&last);
    sRng ^= (unsigned int)last.tick;          /* seed the layout from the clock */

    for (;;) {
        Input in;
        float dt;

        sceCtrlPeekBufferPositive(0, &pad, 1);
        memset(&in, 0, sizeof in);
        read_input(&in, &pad, &prev);

        sceRtcGetCurrentTick(&now);
        dt = (float)((double)(now.tick - last.tick) / 1000000.0);
        last = now;
        if (dt > 0.1f) dt = 0.1f;             /* never let a hitch teleport anyone */
        if (dt <= 0.f) dt = 1.f / 60.f;

        if (G.state == ST_CLASS) {
            menu_input(&in, &pad, &prev);
        } else if (G.state == ST_PLAY) {
            if (in.start) {                   /* freeze and open the menu */
                G.state = ST_PAUSE;
                G.pausePick = PAUSE_RESUME;
                G.pauseNote = 0;
            } else {
                for (i = 0; i < 4; i++) if (in.b[i]) ac_use_ability(i);
                ac_update_player(dt, &in);
                ac_update(dt);
            }
        } else if (G.state == ST_PAUSE) {
            pause_input(&in, &pad, &prev);    /* the world holds still */
        } else {                              /* dead or victorious */
            if (in.b[0]) { G.state = ST_CLASS; }
        }

        music_follow(dt);
        sounds_follow();
        rd_frame(dt);
        prev = pad;
    }

    music_shutdown();
    rd_shutdown();
    sceKernelExitProcess(0);
    return 0;
}
