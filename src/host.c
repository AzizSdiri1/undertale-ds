/* Linux test host: SDL2 window (or headless with scripted input + PPM screenshots). */
#include "rt.h"
#include <SDL2/SDL.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <sys/stat.h>

static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *tex;
static int headless;
static uint32_t frameno;
static char shot_dir[256] = "/tmp";
/* scripted input: lines "frame buttons" */
static struct { uint32_t f, b; } script[4096];
static int n_script;
static uint32_t max_frames = 0xFFFFFFFF;
static int shot_every;

void dbg(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "[%u] ", frameno);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}

uint32_t plat_ticks(void) { return (uint32_t)(SDL_GetPerformanceCounter() / (SDL_GetPerformanceFrequency() / 33513982 + 1)); }
uint32_t plat_ms(void) { return headless ? frameno * 33 : SDL_GetTicks(); }

void plat_init(void) {
    if (headless) return;
    SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO);
    win = SDL_CreateWindow("UNDERTALE DS test host", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 512, 2 * (384 + 8), 0);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    SDL_RenderSetLogicalSize(ren, 256, 392);
    tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR1555, SDL_TEXTUREACCESS_STREAMING, 256, 392);
}

static int quit;
int plat_quit(void) { return quit || frameno >= max_frames; }

/* -ctl: interactive control from stdin (for exploring the game by hand):
     "f N B"      run N frames holding buttons B (bit mask, see BTN_*)
     "shot FILE"  write the full 320x240 frame as PPM
     "dump"       list live instances    "room"  print the room */
static int ctl, ctl_left; static uint32_t ctl_btn;
static int prof_a = -2, prof_b; static uint32_t prof_ic;
static void write_full(const char *path);
static void dump_insts(void);
uint32_t plat_buttons(void) {
    while (ctl && ctl_left <= 0) {
        char line[256];
        fflush(stderr);
        if (!fgets(line, sizeof line, stdin)) { quit = 1; return 0; }
        char arg[200]; unsigned n, b;
        if (sscanf(line, "f %u %u", &n, &b) == 2) { ctl_left = n; ctl_btn = b; }
        else if (sscanf(line, "shot %199s", arg) == 1) { write_full(arg); dbg("shot %s", arg); }
        else if (sscanf(line, "prof %u %u", &n, &b) == 2) {
            extern uint32_t vm_icount;
            ctl_left = n; ctl_btn = b; prof_a = frameno + 1; prof_b = frameno + n; prof_ic = vm_icount;
        }
        else if (sscanf(line, "vars %u", &n) == 1) {
            Inst *it = inst_find(n);
            if (it) for (int k = 0; k < it->vars.cap; k++) {
                VarSlot *v = &it->vars.s[k];
                if (v->key < 0) continue;
                if (v->v.t == VT_REAL) dbg("var %s = %g", names[v->key], v->v.r);
                else if (v->v.t == VT_ARR) dbg("var %s = array %p ver %u", names[v->key], (void *)v->v.a, v->v.a->ver);
                else if (vstrq(v->v)) dbg("var %s = str len %d %p", names[v->key], str_len(v->v), (void *)v->v.s);
                else dbg("var %s = type %d", names[v->key], v->v.t);
            }
        }
        else if (!strncmp(line, "gset ", 5)) {   /* "gset NAME VALUE": set a global (e.g. battlegroup) */
            char nm[64]; double v;
            if (sscanf(line + 5, "%63s %lf", nm, &v) == 2)
                for (int k = 0; k < n_names; k++) if (!strcmp(names[k], nm)) { vunref(globals[k]); globals[k] = vreal(v); }
        }
        else if (!strncmp(line, "create ", 7)) {  /* "create OBJECT [X Y]": instance_create(X, Y, OBJECT), by name or index */
            char nm[64]; double x = 0, y = 0; sscanf(line + 7, "%63s %lf %lf", nm, &x, &y);
            int o = (nm[0] >= '0' && nm[0] <= '9') ? atoi(nm) : asset_find(nm);
            Inst *it = o >= 0 ? inst_create(x, y, o, 0, 1) : 0;
            dbg("create %s -> %d", nm, it ? it->id : -1);
        }
        else if (!strncmp(line, "glob ", 5)) {
            char nm[64]; sscanf(line + 5, "%63s", nm);
            for (int k = 0; k < n_names; k++) if (!strcmp(names[k], nm)) {
                Value v = globals[k];
                if (v.t == VT_REAL) dbg("glob %s = %g", nm, v.r); else dbg("glob %s type %d", nm, v.t);
            }
        }
        else if (!strncmp(line, "goto ", 5)) {    /* "goto ROOM": room_goto(ROOM), by name or index */
            char nm[64]; sscanf(line + 5, "%63s", nm);
            int r = (nm[0] >= '0' && nm[0] <= '9') ? atoi(nm) : asset_find(nm);
            if (r >= 0 && r < n_rooms) room_goto(r);
            dbg("goto %s -> %d", nm, r);
        }
        else if (!strncmp(line, "pos ", 4)) {     /* "pos OBJECT X Y": move the first instance of OBJECT */
            char nm[64]; double x, y;
            if (sscanf(line + 4, "%63s %lf %lf", nm, &x, &y) == 3) {
                int o = asset_find(nm);
                for (int k = 0; k < n_insts; k++) if (!insts[k]->dead && insts[k]->obj == o) {
                    insts[k]->x = insts[k]->xprev = x; insts[k]->y = insts[k]->yprev = y; break;
                }
            }
        }
        else if (!strncmp(line, "dump", 4)) dump_insts();
        else if (!strncmp(line, "room", 4)) dbg("room %s player", cstr_of(vcstr(room_hdr(W.room)->name)));
    }
    if (ctl) { ctl_left--; return ctl_btn; }
    if (headless) {
        uint32_t b = 0;
        for (int i = 0; i < n_script; i++) if (script[i].f <= frameno) b = script[i].b;
        return b;
    }
    SDL_Event e;
    while (SDL_PollEvent(&e)) if (e.type == SDL_QUIT) quit = 1;
    const uint8_t *k = SDL_GetKeyboardState(0);
    uint32_t b = 0;
    if (k[SDL_SCANCODE_Z] || k[SDL_SCANCODE_RETURN]) b |= BTN_A;
    if (k[SDL_SCANCODE_X] || k[SDL_SCANCODE_LSHIFT]) b |= BTN_B;
    if (k[SDL_SCANCODE_C] || k[SDL_SCANCODE_LCTRL]) b |= BTN_X;
    if (k[SDL_SCANCODE_LEFT]) b |= BTN_LEFT;
    if (k[SDL_SCANCODE_RIGHT]) b |= BTN_RIGHT;
    if (k[SDL_SCANCODE_UP]) b |= BTN_UP;
    if (k[SDL_SCANCODE_DOWN]) b |= BTN_DOWN;
    if (k[SDL_SCANCODE_ESCAPE]) quit = 1;
    return b;
}

/* both DS screens, top above bottom, with an 8 pixel grey hinge between them */
static uint16_t scr[256 * 392];
static void write_full(const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6\n320 240\n255\n");
    for (int i = 0; i < 320 * 240; i++) {
        uint16_t c = fb[i];
        unsigned char rgb[3] = { (c & 31) << 3, ((c >> 5) & 31) << 3, ((c >> 10) & 31) << 3 };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}
static void dump_insts(void) {
    for (int k = 0; k < n_insts; k++) {
        Inst *i = insts[k]; if (i->dead) continue;
        char al[128] = ""; int o = 0;
        for (int a = 0; a < 12; a++) if (i->alarm[a] >= 0) o += snprintf(al + o, sizeof al - o, " a%d=%d", a, i->alarm[a]);
        dbg("inst %d %s (%.0f,%.0f)%s%s", i->id, cstr_of(vcstr(objects[i->obj]->name)), i->x, i->y, i->active ? "" : " INACTIVE", al);
    }
}
static void compose(void) {
    compose_screens(scr, scr + 256 * 200);
    for (int i = 256 * 192; i < 256 * 200; i++) scr[i] = 0x318C;
}
static void write_ppm(const char *path) {
    FILE *f = fopen(path, "wb");
    fprintf(f, "P6\n256 392\n255\n");
    for (int i = 0; i < 256 * 392; i++) {
        uint16_t c = scr[i];
        uint8_t rgb[3] = { (c & 31) << 3, ((c >> 5) & 31) << 3, ((c >> 10) & 31) << 3 };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

void plat_present(void) {
    frameno++;
    compose();
    {   /* UT_DUMP=frame : list live instances with their alarms */
        static int df = -2;
        if (df == -2) { const char *e = getenv("UT_DUMP"); df = e ? atoi(e) : -1; }
        if (df >= 0 && (int)frameno == df) for (int k = 0; k < n_insts; k++) {
            Inst *i = insts[k]; if (i->dead) continue;
            char al[128] = ""; int o = 0;
            for (int a = 0; a < 12; a++) if (i->alarm[a] >= 0) o += snprintf(al + o, sizeof al - o, " a%d=%d", a, i->alarm[a]);
            dbg("inst %d %s (%.0f,%.0f)%s%s", i->id, cstr_of(vcstr(objects[i->obj]->name)), i->x, i->y, i->active ? "" : " INACTIVE", al);
        }
    }
    {   /* UT_CODEPROF=from,to : instructions per code entry over that frame range (inclusive of callees) */
        extern uint32_t *vm_codeprof; int a = prof_a, b = prof_b;
        if (prof_a == -2) { const char *e = getenv("UT_CODEPROF"); prof_a = -1; if (e) sscanf(e, "%d,%d", &prof_a, &prof_b); a = prof_a; b = prof_b; }
        if (a >= 0 && (int)frameno == a) { extern uint32_t *vm_fnprof; vm_codeprof = calloc(n_codes, 4); vm_fnprof = calloc(n_names, 4); }
        if (a >= 0 && (int)frameno == b && vm_codeprof) {
            for (int k = 0; k < 15; k++) {
                int best = -1; for (int c = 0; c < n_codes; c++) if (vm_codeprof[c] && (best < 0 || vm_codeprof[c] > vm_codeprof[best])) best = c;
                if (best < 0) break;
                dbg("codeprof %8u  %s", vm_codeprof[best] / (b - a), cstr_of(vcstr(codes[best].name)));
                vm_codeprof[best] = 0;
            }
            extern uint32_t *vm_fnprof;
            for (int k = 0; k < 15; k++) {
                int best = -1; for (int c = 0; c < n_names; c++) if (vm_fnprof[c] && (best < 0 || vm_fnprof[c] > vm_fnprof[best])) best = c;
                if (best < 0) break;
                dbg("fnprof %6u  %s", vm_fnprof[best] / (b - a), names[best]);
                vm_fnprof[best] = 0;
            }
            extern uint32_t vm_icount;
            dbg("instr/frame %u", (vm_icount - prof_ic) / (b - a + 1));
            free(vm_codeprof); free(vm_fnprof); vm_codeprof = vm_fnprof = 0;
        }
    }
    extern uint32_t vm_icount; static uint32_t last; if (getenv("UT_PERF") && frameno % 50 == 0) dbg("instr/frame %u insts %d", (vm_icount - last) / 50, n_insts); if (frameno % 50 == 0) last = vm_icount;
    if (shot_every && frameno % shot_every == 0) {
        char p[300]; snprintf(p, sizeof p, "%s/f%05u.ppm", shot_dir, frameno);
        write_ppm(p);
    }
    if (headless) return;
    static uint16_t tmp[256 * 392];
    for (int i = 0; i < 256 * 392; i++) tmp[i] = scr[i] | 0x8000;
    SDL_UpdateTexture(tex, 0, tmp, 256 * 2);
    SDL_RenderCopy(ren, tex, 0, 0);
    SDL_RenderPresent(ren);
    static uint32_t next;
    uint32_t now = SDL_GetTicks();
    if (next > now) SDL_Delay(next - now);
    next = (next > now ? next : now) + 33;
}

/* ------------------------------------------------------------------ audio (host: silent bookkeeping) */
typedef struct { int snd; int loop; double gain, pitch; uint32_t start; int active; } Voice;
static Voice voices[64];
void snd_init(void) {}
int snd_play(int s, int loop, double prio) {
    (void)prio;
    for (int i = 0; i < 64; i++) if (!voices[i].active) {
        voices[i] = (Voice){ s, loop, 1, 1, plat_ms(), 1 };
        if (getenv("UT_SNDLOG")) dbg("sound %s loop=%d", cstr_of(vcstr(sounds[s].name)), loop);
        return 100000 + i;
    }
    return -1;
}
static Voice *vh(int h) { return h >= 100000 && h < 100064 && voices[h - 100000].active ? &voices[h - 100000] : 0; }
void snd_stop(int h) {
    if (h >= 100000) { Voice *v = vh(h); if (v) v->active = 0; return; }
    for (int i = 0; i < 64; i++) if (voices[i].active && voices[i].snd == h) voices[i].active = 0;
}
void snd_stop_all(void) { for (int i = 0; i < 64; i++) voices[i].active = 0; }
int snd_playing(int h) {
    if (h >= 100000) return vh(h) != 0;
    for (int i = 0; i < 64; i++) if (voices[i].active && voices[i].snd == h) return 1;
    return 0;
}
void snd_gain(int h, double g, int ms) { (void)ms; Voice *v = vh(h); if (v) v->gain = g; }
void snd_pitch(int h, double p) { Voice *v = vh(h); if (v) v->pitch = p; }
void snd_pause(int h, int p) { (void)h; (void)p; }
double snd_get_gain(int h) { Voice *v = vh(h); return v ? v->gain : 0; }
double snd_get_pitch(int h) { Voice *v = vh(h); return v ? v->pitch : 1; }
double snd_get_pos(int h) { Voice *v = vh(h); return v ? (plat_ms() - v->start) / 1000.0 : 0; }
void snd_set_pos(int h, double p) { (void)h; (void)p; }
void snd_update(void) {}

static char savedir[256];
FILE *save_open(const char *name, const char *mode) {
    char p[400]; snprintf(p, sizeof p, "%s/%s", savedir, name);
    return fopen(p, mode);
}
int save_delete(const char *name) { char p[400]; snprintf(p, sizeof p, "%s/%s", savedir, name); return remove(p) == 0; }
int save_rename(const char *a, const char *b) {
    char p[400], q[400]; snprintf(p, sizeof p, "%s/%s", savedir, a); snprintf(q, sizeof q, "%s/%s", savedir, b);
    return rename(p, q) == 0;
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "out/ut";
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-headless")) headless = 1;
        else if (!strcmp(argv[i], "-ctl")) { ctl = 1; headless = 1; }
        else if (!strcmp(argv[i], "-frames")) max_frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-shots")) shot_every = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-shotdir")) snprintf(shot_dir, sizeof shot_dir, "%s", argv[++i]);
        else if (!strcmp(argv[i], "-input")) {
            FILE *f = fopen(argv[++i], "r");
            while (f && n_script < 4096 && fscanf(f, "%u %u", &script[n_script].f, &script[n_script].b) == 2) n_script++;
            if (f) fclose(f);
        }
    }
    snprintf(savedir, sizeof savedir, "%s/../save", dir);
    mkdir(savedir, 0755);
    fb = calloc(SCREEN_W * SCREEN_H, 2);
    plat_init();
    data_init(dir);
    snd_init();
    world_init();
    if (getenv("UT_SELFPROF")) { extern uint32_t *vm_selfprof; vm_selfprof = calloc(n_codes, 4); }
    while (!plat_quit() && !W.game_end) {
        input_update(plat_buttons());
        world_frame();
        snd_update();
        plat_present();
    }
    dbg("exit at room %s", cstr_of(vcstr(room_hdr(W.room)->name)));
    {   /* UT_SELFPROF=file : append "instructions name" for every code entry that ran (tools/aot.py --profile) */
        extern uint32_t *vm_selfprof; const char *p = getenv("UT_SELFPROF");
        FILE *f = p && vm_selfprof ? fopen(p, "a") : 0;
        for (int c = 0; f && c < n_codes; c++) if (vm_selfprof[c]) fprintf(f, "%u %s\n", vm_selfprof[c], cstr_of(vcstr(codes[c].name)));
        if (f) fclose(f);
    }
    return 0;
}

