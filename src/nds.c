/* Nintendo DS platform layer */
#include "rt.h"
#include <nds.h>
#include <fat.h>
#include <filesystem.h>
#include <maxmod9.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <unistd.h>
#include <malloc.h>

#define ROOT "/undertale"
static uint32_t sfx_bytes;   /* sound effects held in RAM (see audio below) */
void *__real_malloc(size_t n);   /* malloc without the low-memory retry (see __wrap_malloc) */
static int bgsub3;
static volatile uint32_t vblanks;
static void on_vblank(void) { vblanks++; }

/* debug lines are kept in a ring and only shown on the sub screen after a fatal error */
static char dlog[12][64]; static int dlog_n;
static int console_on;
void dbg(const char *fmt, ...) {
    char b[160];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    if (console_on) { iprintf("%s\n", b); return; }
    snprintf(dlog[dlog_n++ % 12], 64, "%s", b);
#ifdef AUTOPLAY
    {   /* test build: keep every message in /undertale/save/log.txt */
        static int n;
        FILE *f = n++ < 2000 ? fopen(ROOT "/save/log.txt", n == 1 ? "w" : "a") : 0;
        if (f) { fprintf(f, "%s\n", b); fclose(f); }
    }
#endif
}
void plat_fatal(const char *msg) {
    if (!console_on) {
        consoleDemoInit(); console_on = 1;
        /* largest free block, to diagnose memory problems */
        int lo = 0, hi = 4 << 20;
        while (lo < hi) { int mid = (lo + hi + 1) / 2; void *volatile p = __real_malloc(mid); if (p) { free(p); lo = mid; } else hi = mid - 1; }
        iprintf("UNDERTALE DS stopped:\n%s\nlargest free block: %d KB\nroom %d\n\nlast messages:\n", msg, lo / 1024, W.room);
        for (int i = dlog_n > 12 ? dlog_n - 12 : 0; i < dlog_n; i++) iprintf("%.31s\n", dlog[i % 12]);
    }
    while (1) swiWaitForVBlank();
}

uint32_t plat_ticks(void) { return cpuGetTiming(); }

/* on-screen profiler: hold SELECT (always on in the emulator build).  Shows, per game frame in
   tenths of a millisecond: L logic, D draw, C compose, A audio, I file reads, and fps. */
static const uint8_t font35[18][5] = {
    {7,5,5,5,7},{2,6,2,2,7},{7,1,7,4,7},{7,1,7,1,7},{5,5,7,1,1},{7,4,7,1,7},{7,4,7,5,7},{7,1,1,1,1},
    {7,5,7,5,7},{7,5,7,1,7},{7,5,7,5,5},{4,4,4,4,7},{6,5,5,5,6},{7,4,6,4,4},{7,2,2,2,7},{0,0,0,0,0},{5,7,7,7,5},{7,4,5,5,7}};
static void ov_char(uint16_t *s, int x, int y, int c) {
    for (int r = 0; r < 5; r++) for (int b = 0; b < 3; b++) {
        uint16_t px = (font35[c][r] >> (2 - b)) & 1 ? 0xFFFF : 0x8000;
        for (int k = 0; k < 4; k++) s[(y + r * 2 + k / 2) * 256 + x + b * 2 + (k & 1)] = px;
    }
}
static void ov_num(uint16_t *s, int x, int y, int letter, uint32_t v) {
    ov_char(s, x, y, letter); x += 8;
    char b[8]; int n = 0;
    if (v > 9999) v = 9999;
    do { b[n++] = v % 10; v /= 10; } while (v);
    while (n) { ov_char(s, x, y, b[--n]); x += 8; }
}
static int show_prof;
static uint32_t pf_last[PF_N + 2];
static void overlay(uint16_t *s) {
    /* 1 tick = 1/33513.982 ms; show 0.1 ms units */
    int x = 2;
    static const int let[PF_N] = { 11, 12, 13, 10, 14, 16, 17 };  /* L D C A I N G */
    for (int i = 0; i < 5; i++) { ov_num(s, x, 2, let[i], pf_last[i] * 10 / 33514); x += 48; }
    ov_num(s, 2, 14, 15, pf_last[PF_N]);  /* fps */
    ov_num(s, 50, 14, 16, pf_last[PF_NATIVE] * 10 / 33514);
    ov_num(s, 98, 14, 17, pf_last[PF_GPU] * 10 / 33514);
    extern int gpu_uploads; int gpu_free_kb(void);
    static int up_last;
    ov_num(s, 2, 26, 14, up_last); up_last = gpu_uploads; gpu_uploads = 0;   /* I = uploads last frame */
    ov_num(s, 50, 26, 13, gpu_free_kb());                                     /* F = free texture KB */
    extern int dcache_hits; ov_num(s, 98, 26, 12, dcache_hits); dcache_hits = 0;   /* D = draw-cache hits */
}
uint32_t plat_ms(void) { return vblanks * 1000 / 60; }
int plat_quit(void) { return 0; }

#ifdef AUTOPLAY
/* test build: replay the scripted route (same file the Linux host uses), frame by frame */
#ifdef AUTOPLAY_ROUTE
#include "test_route.h"   /* -DAUTOPLAY_ROUTE -I<folder holding the generated route> */
#else
#include "autoplay_route.h"
#endif
uint32_t plat_buttons(void) {
    static uint32_t frame, idx, state;
    scanKeys();
    while (idx < sizeof route / sizeof route[0] && route[idx][0] <= frame) state = route[idx++][1];
    frame++;
    return state;
}
#else
uint32_t plat_buttons(void) {
    scanKeys();
    uint32_t k = keysHeld(), b = 0;
    if (k & KEY_A) b |= BTN_A;
    if (k & KEY_B) b |= BTN_B;
    if (k & (KEY_X | KEY_Y | KEY_START)) b |= BTN_X;
    if (k & KEY_LEFT) b |= BTN_LEFT;
    if (k & KEY_RIGHT) b |= BTN_RIGHT;
    if (k & KEY_UP) b |= BTN_UP;
    if (k & KEY_DOWN) b |= BTN_DOWN;
    return b;
}
#endif

void plat_init(void) {
    irqSet(IRQ_VBLANK, on_vblank);
    irqEnable(IRQ_VBLANK);
    /* main engine: 3D (textures in VRAM A+B, palettes in E, see gpu.c).
       sub engine: a 16-bit bitmap from VRAM C plus a 4x3 grid of 64x64 bitmap sprites from VRAM D;
       in battles the 3D picture alternates between the screens and display capture keeps the
       other screen's half alive (C and D take turns), like libnds' 3D_Both_Screens example. */
    videoSetMode(MODE_0_3D);
    videoSetModeSub(MODE_5_2D);
    vramSetBankC(VRAM_C_SUB_BG);
    vramSetBankD(VRAM_D_LCD);
    bgsub3 = bgInitSub(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    dmaFillWords(0, bgGetGfxPtr(bgsub3), 256 * 192 * 2);
    oamInit(&oamSub, SpriteMapping_Bmp_2D_256, false);
    for (int y = 0, id = 0; y < 3; y++) for (int x = 0; x < 4; x++, id++) {
        oamSub.oamMemory[id].attribute[0] = ATTR0_BMP | ATTR0_SQUARE | (64 * y);
        oamSub.oamMemory[id].attribute[1] = ATTR1_SIZE_64 | (64 * x);
        oamSub.oamMemory[id].attribute[2] = ATTR2_ALPHA(1) | (8 * 32 * y) | (8 * x);
    }
    swiWaitForVBlank();
    oamUpdate(&oamSub);
    gpu_init();
    lcdMainOnTop();
}

static void sub_show(int bg, int spr) {
    videoSetModeSub(MODE_5_2D | (bg ? DISPLAY_BG3_ACTIVE : 0) | (spr ? DISPLAY_SPR_ACTIVE | DISPLAY_SPR_2D_BMP_256 : 0));
}

void plat_present(void) {
    static uint32_t last, fps_t, fps_n;
    static int prev_layout = -1;
    uint32_t t = plat_ticks();
    fps_n++;
    if (vblanks - fps_t >= 60) { pf_last[PF_N] = fps_n; fps_n = 0; fps_t = vblanks; }
#ifdef EMU
    show_prof = 1;
#else
    show_prof = (keysHeld() & KEY_SELECT) != 0;
#endif
    int cx, cy;
    gpu_window(&cx, &cy);
    int menu = layout == 0 && gpu_has_bottom();   /* overworld menu open: it goes to the bottom screen */
    if (layout == 0 && !menu) {
        /* 30 fps like the original: 2 vblanks per game frame */
        while (vblanks - last < 2) swiWaitForVBlank();
        last = vblanks;
        while (REG_DISPCAPCNT & DCAP_ENABLE);
        lcdMainOnTop();
        vramSetBankD(VRAM_D_LCD);
        vramSetBankC(VRAM_C_SUB_BG);
        if (show_prof) {
            uint16_t *s = bgGetGfxPtr(bgsub3);
            if (prev_layout != 0 || !(vblanks & 63)) dmaFillWords(0, s, 256 * 192 * 2);
            overlay(s);
        }
        sub_show(show_prof, 0);
        gpu_submit(cx, cy, -1);
    } else {
        /* two pictures, one per screen: battle halves, or the overworld (top) + its menu (bottom) */
        int bx = cx, by = split_px, tx = cx, ty = split_px - 192, wb = -1, wt = -1;
        if (menu) { gpu_window_bottom(&bx, &by); ty = cy; wb = 1; wt = 0; }
        /* Battle: the 3D engine draws one half per vblank and display capture keeps the other half.
           Order matters so that a slow game frame can never show a stale half: we end every game
           frame with the TOP half live on the top LCD and the captured BOTTOM half (bank C) on the
           bottom LCD, which stays correct however long the next frame's logic takes.
           step 1: render the bottom half on the bottom LCD and capture it into C;
                   the top LCD (sub engine) shows the top half captured into D last frame */
        /* battle: the whole box and button row on the bottom screen, slightly squeezed */
        if (menu) gpu_submit(bx, by, wb); else gpu_submit_w(BATTLE_BOX_X, by, wb, BATTLE_BOX_W);
        swiWaitForVBlank();
        while (REG_DISPCAPCNT & DCAP_ENABLE);
        lcdMainOnBottom();
        vramSetBankC(VRAM_C_LCD);
        vramSetBankD(VRAM_D_SUB_SPRITE);
        sub_show(0, 1);
        REG_DISPCAPCNT = DCAP_BANK(DCAP_BANK_VRAM_C) | DCAP_ENABLE | DCAP_SIZE(DCAP_SIZE_256x192);
        /* step 2: render the top half on the top LCD (it stays live while the game runs) and
           capture it into D for the next frame; the bottom LCD shows the bottom half from C */
        gpu_submit(tx, ty, wt);
        swiWaitForVBlank();
        while (REG_DISPCAPCNT & DCAP_ENABLE);
        lcdMainOnTop();
        vramSetBankD(VRAM_D_LCD);
        vramSetBankC(VRAM_C_SUB_BG);
        sub_show(1, 0);
        REG_DISPCAPCNT = DCAP_BANK(DCAP_BANK_VRAM_D) | DCAP_ENABLE | DCAP_SIZE(DCAP_SIZE_256x192);
        last = vblanks;
    }
    prev_layout = layout;
    gpu_end_frame();
    prof[PF_COMPOSE] += plat_ticks() - t;
    for (int i = 0; i < PF_N; i++) { pf_last[i] = prof[i]; prof[i] = 0; }
#ifdef AUTOPLAY
    {   /* test build: every 30 game frames append the average times (0.1 ms) to /undertale/save/perf.txt */
        static uint32_t sum[PF_N], worst, n, frame;
        uint32_t ld = pf_last[PF_LOGIC] + pf_last[PF_DRAW];
        for (int i = 0; i < PF_N; i++) sum[i] += pf_last[i];
        if (ld > worst) worst = ld;
        n++; frame++;
        if (n == 30) {
            int lo = 0, hi = 4 << 20;   /* largest free block */
            while (lo < hi) { int mid = (lo + hi + 1) / 2; void *volatile p = __real_malloc(mid); if (p) { free(p); lo = mid; } else hi = mid - 1; }
            FILE *f = fopen(ROOT "/save/perf.txt", frame == 30 ? "w" : "a");
            if (f) {
                void data_mem(int *, int *); int gb, cb; data_mem(&gb, &cb);
                struct mallinfo mi = mallinfo();
                fprintf(f, "[heap %4dK gfx %3dK code %3dK sfx %3luK] ", mi.uordblks / 1024, gb / 1024, cb / 1024, (unsigned long)sfx_bytes / 1024);
                fprintf(f, "frame %5lu %-22s logic %4lu draw %4lu compose %4lu audio %3lu io %3lu native %4lu worst %4lu free %4dK fps %lu\n",
                        (unsigned long)frame, cstr_of(vcstr(room_hdr(W.room)->name)),
                        (unsigned long)(sum[PF_LOGIC] * 10 / 33514 / n), (unsigned long)(sum[PF_DRAW] * 10 / 33514 / n),
                        (unsigned long)(sum[PF_COMPOSE] * 10 / 33514 / n), (unsigned long)(sum[PF_AUDIO] * 10 / 33514 / n),
                        (unsigned long)(sum[PF_IO] * 10 / 33514 / n), (unsigned long)(sum[PF_NATIVE] * 10 / 33514 / n),
                        (unsigned long)(worst * 10 / 33514), lo / 1024, (unsigned long)pf_last[PF_N]);
                fclose(f);
            }
            for (int i = 0; i < PF_N; i++) sum[i] = 0;
            worst = 0; n = 0;
            if (frame % 600 == 0) {
                void vm_fnprof_dump(int);
                dbg("frame %lu: slowest functions", (unsigned long)frame);
                vm_fnprof_dump(600);
            }
        }
    }
#endif
}

/* ------------------------------------------------------------------ audio
   music (external .ogg in the original) is streamed from the SD card through maxmod;
   sound effects are loaded to RAM and played on hardware channels. */
#define MAXV 8
typedef struct {
    int active, snd, loop, paused;
    FILE *f; uint32_t len, pos;   /* samples; pos is the current sample (a 16.16 position overflowed
                                     after 65536 samples, so music looped its first 3 seconds) */
    uint32_t frac;                /* fraction of a sample (16 bits), for pitch */
    uint32_t fpos;
    int32_t gain, target, step;  /* 0..65536 */
    int frames_left;
    uint32_t pitch;              /* 16.16 */
    int chan;                    /* hw channel for effects */
    uint32_t start_ms, dur_ms;
} Voice;
static Voice V[MAXV];
static int16_t *sfx_cache[1024];
static uint32_t sfx_len[1024];

static int is_music(int s) { return !(sounds[s].flags & 1); }

static int16_t rbuf[MAXV][1024];
static int rlen[MAXV], rpos[MAXV];

static mm_word stream_cb(mm_word length, mm_addr dest, mm_stream_formats format) {
    (void)format;
    int16_t *out = dest;
    static int32_t acc[2048];
    int n = length > 2048 ? 2048 : length;
    memset(acc, 0, n * 4);
    for (int v = 0; v < MAXV; v++) {
        Voice *s = &V[v];
        if (!s->active || !s->f || s->paused) continue;
        for (int i = 0; i < n; i++) {
            /* pitch: advance by s->pitch (16.16) per output sample */
            uint32_t idx = s->pos;
            if (idx >= s->len) {
                if (s->loop) { s->pos = 0; s->frac = 0; idx = 0; s->fpos = 0xFFFFFFFF; }
                else { s->active = 0; break; }
            }
            /* read through a small buffer */
            if (s->fpos == 0xFFFFFFFF || idx < s->fpos || idx >= s->fpos + rlen[v]) {
                fseek(s->f, idx * 2, SEEK_SET);
                rlen[v] = fread(rbuf[v], 2, 1024, s->f);
                s->fpos = idx;
                if (rlen[v] <= 0) { s->active = 0; break; }
            }
            int32_t smp = rbuf[v][idx - s->fpos];
            acc[i] += (smp * (s->gain >> 4) * 5) >> 13;   /* x2.5: the stream is quieter than the hardware SFX channels */
            s->frac += s->pitch;
            s->pos += s->frac >> 16;
            s->frac &= 0xFFFF;
            if (s->frames_left > 0) {
                s->gain += s->step;
                if (--s->frames_left == 0) s->gain = s->target;
            }
        }
    }
    for (int i = 0; i < n; i++) {
        int32_t x = acc[i];
        out[i] = x > 32767 ? 32767 : x < -32768 ? -32768 : x;
    }
    return n;
}

void snd_init(void) {
    soundEnable();
    mm_ds_system sys = { 0 };
    mmInit(&sys);
    mm_stream st = { 0 };
    st.sampling_rate = 22050;
    st.buffer_length = 2048;
    st.callback = stream_cb;
    st.format = MM_STREAM_16BIT_MONO;
    st.timer = MM_TIMER0;
    st.manual = true;
    mmStreamOpen(&st);
}

static FILE *snd_file(int s, uint32_t *len) {
    char p[96];
    snprintf(p, sizeof p, "%s/snd/%d.raw", data_dir(), s);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    *len = ftell(f) / 2;
    fseek(f, 0, SEEK_SET);
    return f;
}

int snd_play(int s, int loop, double prio) {
    (void)prio;
    if (s < 0 || s >= n_sounds) return -1;
    int v;
    for (v = 0; v < MAXV; v++) if (!V[v].active) break;
    if (v == MAXV) return -1;
    Voice *x = &V[v];
    memset(x, 0, sizeof *x);
    x->snd = s; x->loop = loop; x->gain = x->target = (int32_t)(sounds[s].volume * 65536); x->pitch = 1 << 16;
    x->start_ms = plat_ms(); x->chan = -1; x->fpos = 0xFFFFFFFF;
    if (is_music(s)) {
        x->f = snd_file(s, &x->len);
        if (!x->f) return -1;
        x->dur_ms = x->len * 1000ull / 22050;
        x->active = 1;
    } else {
        if (!sfx_cache[s] && s < 1024) {
            uint32_t len; FILE *f = snd_file(s, &len);
            if (!f) return -1;
            if (sfx_bytes + len * 2 > 192 * 1024)
                for (int i = 0; i < 1024; i++) if (sfx_cache[i]) { free(sfx_cache[i]); sfx_cache[i] = 0; sfx_bytes -= sfx_len[i] * 2; }
            sfx_cache[s] = malloc(len * 2);
            if (!sfx_cache[s]) { fclose(f); return -1; }
            if (fread(sfx_cache[s], 2, len, f) != len) {}
            fclose(f);
            DC_FlushRange(sfx_cache[s], len * 2);
            sfx_len[s] = len; sfx_bytes += len * 2;
        }
        int vol = (int)(sounds[s].volume * 127);
        x->chan = soundPlaySample(sfx_cache[s], SoundFormat_16Bit, sfx_len[s] * 2, 22050, vol > 127 ? 127 : vol, 64, loop, 0);
        x->dur_ms = sfx_len[s] * 1000ull / 22050;
        x->active = 1;
    }
    return 100000 + v;
}

/* low memory (see __wrap_malloc): drop the sound effects no hardware channel is playing */
static void voice_expire(Voice *x);
static void sfx_release(void) {
    for (int i = 0; i < 1024; i++) {
        if (!sfx_cache[i]) continue;
        int busy = 0;
        for (int v = 0; v < MAXV; v++) { voice_expire(&V[v]); if (V[v].active && V[v].chan >= 0 && V[v].snd == i) busy = 1; }
        if (!busy) { free(sfx_cache[i]); sfx_cache[i] = 0; sfx_bytes -= sfx_len[i] * 2; }
    }
}

/* Every allocation goes through these (nds/Makefile links with --wrap): when the heap is out of
   room, empty the caches (pictures not drawn this frame, bytecode not running, idle sound
   effects) and try once more, instead of failing in the middle of a game event. */
void *__real_malloc(size_t n);
void *__real_calloc(size_t n, size_t m);
void *__real_realloc(void *p, size_t n);
static int low_memory(void) {
    static int busy;
    if (busy) return 0;
    busy = 1;
    void gfx_flush(void), code_release(void);
    gfx_flush(); code_release(); sfx_release();
    dbg("low memory: caches emptied");   /* still busy: an allocation in here just fails */
    busy = 0;
    return 1;
}
void *__wrap_malloc(size_t n) { void *p = __real_malloc(n); if (!p && n && low_memory()) p = __real_malloc(n); return p; }
void *__wrap_calloc(size_t n, size_t m) { void *p = __real_calloc(n, m); if (!p && n && m && low_memory()) p = __real_calloc(n, m); return p; }
void *__wrap_realloc(void *q, size_t n) { void *p = __real_realloc(q, n); if (!p && n && low_memory()) p = __real_realloc(q, n); return p; }

static void voice_stop(Voice *x) {
    if (!x->active) return;
    if (x->chan >= 0) soundKill(x->chan);
    if (x->f) fclose(x->f);
    x->f = 0; x->active = 0;
}
static Voice *vh(int h) { return h >= 100000 && h < 100000 + MAXV && V[h - 100000].active ? &V[h - 100000] : 0; }
void snd_stop(int h) {
    if (h >= 100000) { Voice *x = vh(h); if (x) voice_stop(x); return; }
    for (int i = 0; i < MAXV; i++) if (V[i].active && V[i].snd == h) voice_stop(&V[i]);
}
void snd_stop_all(void) { for (int i = 0; i < MAXV; i++) voice_stop(&V[i]); }
static void voice_expire(Voice *x) {
    if (x->active && x->chan >= 0 && !x->loop && plat_ms() - x->start_ms > x->dur_ms) { x->active = 0; x->chan = -1; }
}
int snd_playing(int h) {
    if (h >= 100000) { Voice *x = vh(h); if (x) voice_expire(x); return vh(h) != 0; }
    for (int i = 0; i < MAXV; i++) { voice_expire(&V[i]); if (V[i].active && V[i].snd == h) return 1; }
    return 0;
}
static void each(int h, void (*fn)(Voice *, double, int), double a, int b) {
    if (h >= 100000) { Voice *x = vh(h); if (x) fn(x, a, b); return; }
    for (int i = 0; i < MAXV; i++) if (V[i].active && V[i].snd == h) fn(&V[i], a, b);
}
static void do_gain(Voice *x, double g, int ms) {
    int32_t t = (int32_t)(g * 65536);
    if (x->chan >= 0) { soundSetVolume(x->chan, g > 1 ? 127 : (int)(g * 127)); x->gain = t; return; }
    if (ms <= 0) { x->gain = x->target = t; x->frames_left = 0; return; }
    int samples = ms * 22;
    x->target = t; x->step = (t - x->gain) / samples; x->frames_left = samples;
}
static void do_pitch(Voice *x, double p, int u) { (void)u; x->pitch = (uint32_t)(p * 65536); if (x->chan >= 0) soundSetFreq(x->chan, (int)(22050 * p)); }
static void do_pause(Voice *x, double p, int u) { (void)u; x->paused = p > 0.5; if (x->chan >= 0 && p > 0.5) soundPause(x->chan); else if (x->chan >= 0) soundResume(x->chan); }
static void do_pos(Voice *x, double p, int u) { (void)u; x->pos = p > 0 ? (uint32_t)(p * 22050) : 0; x->frac = 0; x->fpos = 0xFFFFFFFF; }
void snd_gain(int h, double g, int ms) { each(h, do_gain, g, ms); }
void snd_pitch(int h, double p) { each(h, do_pitch, p, 0); }
void snd_pause(int h, int p) { each(h, do_pause, p, 0); }
double snd_get_gain(int h) { Voice *x = vh(h); return x ? x->gain / 65536.0 : 0; }
double snd_get_pitch(int h) { Voice *x = vh(h); return x ? x->pitch / 65536.0 : 1; }
double snd_get_pos(int h) { Voice *x = vh(h); return x ? x->pos / 22050.0 : 0; }
void snd_set_pos(int h, double p) { each(h, do_pos, p, 0); }
void snd_update(void) { uint32_t t = plat_ticks(); mmStreamUpdate(); prof[PF_AUDIO] += plat_ticks() - t; }

/* ------------------------------------------------------------------ saves */
FILE *save_open(const char *name, const char *mode) {
    char p[160]; snprintf(p, sizeof p, ROOT "/save/%s", name);
    return fopen(p, mode);
}
int save_delete(const char *name) { char p[160]; snprintf(p, sizeof p, ROOT "/save/%s", name); return remove(p) == 0; }
int save_rename(const char *a, const char *b) {
    char p[160], q[160]; snprintf(p, sizeof p, ROOT "/save/%s", a); snprintf(q, sizeof q, ROOT "/save/%s", b);
    remove(q);
    return rename(p, q) == 0;
}

int main(void) {
    defaultExceptionHandler();
    plat_init();
    cpuStartTiming(2);
#ifdef EMU
    if (!nitroFSInit(NULL)) plat_fatal("NitroFS init failed");
#define ROOTDIR "nitro:/undertale"
#else
    if (!fatInitDefault()) plat_fatal("FAT init failed.\nIs the game DLDI-patched\nfor your flashcart?");
#define ROOTDIR ROOT
#endif
    mkdir(ROOT "/save", 0777);
    FILE *probe = fopen(ROOTDIR "/data/code.bin", "rb");
    if (!probe) plat_fatal("missing " ROOTDIR "/data on the SD card");
    fclose(probe);
    data_init(ROOTDIR "/data");
    snd_init();
    world_init();
    while (!W.game_end) {
        input_update(plat_buttons());
        world_frame();
        snd_update();
        plat_present();
    }
    return 0;
}
