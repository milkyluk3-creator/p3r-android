// Unreal console variables found by their registered names, and the texture streaming pool the profile's ue_texture_pool raises.
// The rewriter finds each TAutoConsoleVariable the host may write in main (dm/tools/ue_cvar.py: its static constructor's registration, in any Unreal 4 / 5 build) and names it in main's
// fixups (UE_CVAR:<name>); the object holds at +0x10 the pointer to the variable's value, the game thread's copy, then the render thread's. Called on every present (hle_nvn.c)
#include "hle.h"
#include <string.h>

static int rd(uint64_t a, void *out, size_t n) { return a >= 0x1000 && !plat_mem_read(a, out, n); }

// main's offset of the TAutoConsoleVariable registered under `name`, 0 if the rewriter found none (not an Unreal main, not one of ue_cvar.py's NAMES, or registered at two objects)
uint64_t dm_ue_cvar(const char *name) {
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main"))
        for (int k = 0; k < g_mod[i].n_ue_cvar; k++) if (!strcmp(g_mod[i].ue_cvar[k].name, name)) return g_mod[i].ue_cvar[k].off;
    return 0;
}

// PEANUTS: Unreal graphics settings, for every Unreal Engine game whose main has the variables (the rewriter finds them by name: dm/tools/ue_cvar.py NAMES). A preset is an environment switch
// (DM_UE_<NAME>=1: a profile option, the launcher's Graphics choices; live, read every few presents): while it is on the variables it names hold its values, in the game thread's copy and the
// render thread's, written each time because the game's own scalability settings write them again; when it goes off each variable gets back the value it had when the host first wrote it.
// The variables are read where the renderer reads them (shadow map sizes, texture streaming bias, effect qualities, view distance), no callback runs; a variable the game's renderer does not
// read has no effect (Persona 3 Reload's own passes may ignore some: the log's `main: Unreal graphics` lines say what was written)
typedef struct { const char *name; char type; } ue_cv_t;   // type: 'i' int32, 'f' float
static const ue_cv_t UE_CV[] = {
    {"r.Shadow.MaxResolution", 'i'}, {"r.Shadow.MaxCSMResolution", 'i'}, {"r.Shadow.CSM.MaxCascades", 'i'}, {"r.Shadow.DistanceScale", 'f'},
    {"r.Streaming.MipBias", 'f'}, {"r.MipMapLODBias", 'f'}, {"r.MaxAnisotropy", 'i'},
    {"r.SSR.Quality", 'i'}, {"r.DepthOfFieldQuality", 'i'}, {"r.MotionBlurQuality", 'i'}, {"r.AmbientOcclusionLevels", 'i'}, {"r.SSS.Quality", 'i'}, {"r.LightFunctionQuality", 'i'}, {"r.EyeAdaptationQuality", 'i'},
    {"r.ViewDistanceScale", 'f'}, {"r.StaticMeshLODDistanceScale", 'f'},
    {"r.DynamicRes.OperationMode", 'i'}, {"r.DynamicRes.MinScreenPercentage", 'f'}, {"r.DynamicRes.MaxScreenPercentage", 'f'},
    {"r.TemporalAA.Upsampling", 'i'}, {"r.Upscale.Quality", 'i'},
    {"r.Streaming.PoolSize", 'c'},   // P3R-Android: 'c', an int32 cap: written only when the game's own value is larger or not set (< 0, the engine's own size), never raised
    {"r.ScreenPercentage", 'f'},     // P3R-Android 1.1.3.43: found at run time (ue_cvar_rt below): not in the rewriter's NAMES of the user's prepared game
};
enum { UE_CV_N = sizeof UE_CV / sizeof *UE_CV };
enum { SH_RES, SH_CSM, SH_CASC, SH_SHDIST, MIPB, MIPLOD, ANISO, SSR, DOF, MBLUR, AO, SSS, LFUNC, EYE, VDIST, LODDIST, DRMODE, DRMIN, DRMAX, TAAU, UPQ, TEXPOOL, SCRPCT };

// P3R-Android 1.1.3.43: a variable the rewriter did not look for (ue_cvar.py NAMES when the user's game was prepared), found in main as it runs by the same search as
// ue_cvar.py find / registered_at (a port: the name's UTF-16 or UTF-32 string in read-only data, each adrp + add of it in the code, the registration after it: a bl with x0
// an address made by adrp + add, the variable's constructor; or a blr with the name in x1 and the value pointer stored, str x0, [xN, #0x10], into the object). Persona 3
// Reload's fights draw at r.ScreenPercentage (100) with its dynamic resolution paused (1.1.3.42: the main pass 1920x1080 in a fight with r.DynamicRes.OperationMode held at 2),
// and the name was not in NAMES. 0 = not found, or found at more than one object (logged once)
static uint32_t rt_w(const uint8_t *img, uint64_t a) { uint32_t w; memcpy(&w, img + a, 4); return w; }
static int rt_adrp(uint32_t w) { return (w & 0x9F000000) == 0x90000000; }
static int64_t rt_page(uint32_t w, uint64_t pc) { int64_t imm = (int64_t)((((uint64_t)(w >> 5) & 0x7FFFF) << 2) | ((w >> 29) & 3)) << 12; if (imm & (1ll << 32)) imm -= 1ll << 33; return (int64_t)(pc & ~0xFFFull) + imm; }
static int rt_add(uint32_t w, int *d, int *n, uint64_t *imm) { if ((w & 0xFF800000) != 0x91000000) return 0; *d = w & 31; *n = (w >> 5) & 31; *imm = (uint64_t)((w >> 10) & 0xFFF) << (12 * ((w >> 22) & 1)); return 1; }
static int64_t rt_registered_at(const uint8_t *img, uint64_t text_end, uint64_t j) {
    int nd, nn; uint64_t nim;
    if (!rt_add(rt_w(img, j), &nd, &nn, &nim) || (nd != 1 && nd != 2)) return -1;
    int nreg = nd, name = 0, registered = 0; int64_t val[32]; uint8_t have[32]; memset(have, 0, sizeof have);
    uint64_t t0 = j >= 64 ? j - 64 : 0, t1 = j + 192 < text_end ? j + 192 : text_end;
    for (uint64_t t = t0; t < t1; t += 4) {
        uint32_t u = rt_w(img, t);
        int call = (u & 0xFC000000) == 0x94000000 || (u & 0xFFFFFC1F) == 0xD63F0000;
        if (t < j && (call || (u & 0xFC000000) == 0x14000000 || u == 0xD65F03C0)) { memset(have, 0, sizeof have); continue; }
        if (call) {
            if (!registered) {
                if (!name) return -1;
                if (u >> 26 == 0x25) return have[0] ? val[0] : -1;   // the variable's constructor
                if (nreg != 1) return -1;
                registered = 1;
            }
            for (int r = 0; r < 19; r++) have[r] = 0;
            name = 0; continue;
        }
        if ((u & 0xFC000000) == 0x14000000 || u == 0xD65F03C0) break;
        if (registered && (u & 0xFFC0001F) == 0xF9000000 && ((u >> 10) & 0xFFF) == 2 && have[(u >> 5) & 31]) return val[(u >> 5) & 31];   // str x0, [xN, #0x10]
        int ad, an, d = u & 31, vk = 0; uint64_t aim; int64_t v = 0;
        if (rt_adrp(u)) { if (registered && d == nreg) break; v = rt_page(u, t); vk = 1; }
        else if (rt_add(u, &ad, &an, &aim)) { if (have[an]) { v = val[an] + (int64_t)aim; vk = 1; } }
        else if ((u & 0xFFE0FFE0) == 0xAA0003E0) { int sr = (u >> 16) & 31; if (have[sr]) { v = val[sr]; vk = 1; } }
        else if ((u & 0x0A000000) == 0x08000000) {
            if (!((u >> 22) & 1)) continue;                                 // a store writes no register
            if ((u & 0x3A000000) == 0x28000000) have[(u >> 10) & 31] = 0;    // ldp: its second register too
        }
        else if ((u & 0x1C000000) == 0x14000000) continue;                  // branches, system instructions
        if (d == nreg) name = t == j;
        if (vk) { val[d] = v; have[d] = 1; } else have[d] = 0;
    }
    return -1;
}
static uint64_t ue_cvar_rt(const char *name) {
    static char done[4][40]; static uint64_t got[4]; static int nd;
    for (int i = 0; i < nd; i++) if (!strcmp(done[i], name)) return got[i];
    if (nd == 4 || strlen(name) >= sizeof done[0]) return 0;
    uint64_t res = 0; const module_t *m = NULL;
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) m = &g_mod[i];
    if (m && m->base && m->ro_off && m->data_off > m->ro_off) {
        const uint8_t *img = (const uint8_t *)m->base; uint64_t text_end = m->text_end && m->text_end <= m->ro_off ? m->text_end : m->ro_off;
        int64_t objs[4]; int no = 0; size_t nl = strlen(name);
        for (int z = 2; z <= 4; z += 2) {
            uint8_t pat[200]; size_t pl = 0;
            for (size_t c = 0; c < nl && pl + 2 * (size_t)z < sizeof pat; c++) { memset(pat + pl, 0, (size_t)z); pat[pl] = (uint8_t)name[c]; pl += (size_t)z; }
            memset(pat + pl, 0, (size_t)z); pl += (size_t)z;
            const uint8_t *b = img + m->ro_off, *e = img + m->data_off;
            for (const uint8_t *q = b; q < e && (q = memmem(q, (size_t)(e - q), pat, pl)); q += z) {
                uint64_t so = (uint64_t)(q - img); if (so % (uint64_t)z) continue;
                uint64_t lo = so & 0xFFF; int64_t page = (int64_t)(so & ~0xFFFull);
                for (uint64_t j = 0; j + 4 <= text_end; j += 4) {
                    uint32_t w = rt_w(img, j);
                    if ((w & 0xFFC00000) != 0x91000000 || ((w >> 10) & 0xFFF) != lo) continue;   // add xD, xN, #lo (not shifted)
                    int an = (w >> 5) & 31, ok = 0;
                    for (uint64_t i = j >= 20 ? j - 20 : 0; i < j && !ok; i += 4) { uint32_t x = rt_w(img, i); ok = rt_adrp(x) && (int)(x & 31) == an && rt_page(x, i) == page; }
                    if (!ok) continue;
                    int64_t o = rt_registered_at(img, text_end, j);
                    if (o < 0) continue;
                    int seen = 0; for (int k = 0; k < no; k++) seen |= objs[k] == o;
                    if (!seen && no < 4) objs[no++] = o;
                }
            }
        }
        if (no == 1 && (uint64_t)objs[0] >= m->data_off) res = (uint64_t)objs[0];
        LOG("main: Unreal graphics: %s %s (searched in main as it runs: %d registration%s)", name, res ? "found" : "not found", no, no == 1 ? "" : "s");
        if (res) LOG("main: Unreal graphics: %s at main+%#llx", name, (unsigned long long)res);
    }
    snprintf(done[nd], sizeof done[0], "%s", name); got[nd++] = res;
    return res;
}
static const struct { const char *env; int n; struct { int cv; double v; } set[6]; } UE_PRESET[] = {
    {"DM_UE_SHADOW_MED",  2, {{SH_RES, 1024}, {SH_CSM, 1024}}},
    {"DM_UE_SHADOW_LOW",  3, {{SH_RES, 512}, {SH_CSM, 512}, {SH_CASC, 2}}},
    {"DM_UE_TEX_LOW",     2, {{MIPB, 1}, {ANISO, 4}}},
    {"DM_UE_TEX_LOWEST",  3, {{MIPB, 2}, {ANISO, 1}, {MIPLOD, 1}}},
    {"DM_UE_FX_REDUCED",  3, {{SSR, 0}, {DOF, 0}, {MBLUR, 0}}},
    {"DM_UE_FX_MINIMAL",  6, {{SSR, 0}, {DOF, 0}, {MBLUR, 0}, {AO, 0}, {SSS, 0}, {EYE, 0}}},
    // P3R-Android 1.1.3.38: the view distance (r.ViewDistanceScale) is left alone; these only make models simplify sooner. Unreal culls a primitive when the distance from the
    // camera to its bounds' centre is past its draw distance times that scale, so at 0.5 (Shortest, 1.1.3.28-37) a large mesh whose centre lies far away went while the camera
    // stood on it: Persona 3 Reload's school path (1.1.3.33 and 1.1.3.37, the same frame of the same scene) drew characters and trees over a blue void, the dorm's walls and
    // floor black with the chairs and lamp near the camera drawn, cutscene backgrounds black. Its cached copy changes only when the game sets a variable (the scalability
    // sink), so the cull came and went with menus and scene changes
    {"DM_UE_DIST_SHORT",  1, {{LODDIST, 1.5}}},
    {"DM_UE_DIST_SHORTEST", 1, {{LODDIST, 3}}},
    // the scene's size: Unreal's dynamic resolution held at a single percentage of the output in each axis, upscaled by the engine before its UI. Persona 3 Reload runs dynamic resolution always on
    // (r.DynamicRes.OperationMode 2, 65 to 100 percent) and its r.ScreenPercentage has no effect, but on the host its heuristic stays at 100: every pass sized from the view, compute too, shrinks
    // P3R-Android 1.1.3.42: and r.DynamicRes.OperationMode held at 2 (on): the TB710FU's fights drew the scene at 1920x1080 with RES_33 on (1.1.3.41: the main pass's targets
    // 636x360 in Tartarus, 1920x1080 in its fight: the game's dynamic resolution off there, its 100 % screen percentage in force), the GPU 24 ms a frame and the RAM short
    // 1.1.3.43: and r.ScreenPercentage, the size the fights draw at (dynamic resolution paused there: 1.1.3.42's fights still 1920x1080 with the mode held)
    {"DM_UE_RES_HIGH",    4, {{DRMIN, 85}, {DRMAX, 85}, {DRMODE, 2}, {SCRPCT, 85}}},
    {"DM_UE_RES_MED",     4, {{DRMIN, 75}, {DRMAX, 75}, {DRMODE, 2}, {SCRPCT, 75}}},
    {"DM_UE_RES_LOW",     4, {{DRMIN, 67}, {DRMAX, 67}, {DRMODE, 2}, {SCRPCT, 67}}},
    {"DM_UE_RES_LOWEST",  4, {{DRMIN, 50}, {DRMAX, 50}, {DRMODE, 2}, {SCRPCT, 50}}},
    {"DM_UE_RES_40",      4, {{DRMIN, 40}, {DRMAX, 40}, {DRMODE, 2}, {SCRPCT, 40}}},   // P3R-Android: the TB710FU's fights (GPU 40 ms a frame at 50 %)
    // the Upscaler's GSR 2: the engine's temporal upsampling on, so its TAA pass upscales from the scene's size to the screen's, and the host runs that pass as Snapdragon GSR 2
    // (dm/gfx/vk_android/vka_draw.c taa_gsr2 reads DM_UE_GSR2 too); off, the game's TAA at the scene's size and its own spatial upscale after the post effects
    {"DM_UE_GSR2",        1, {{TAAU, 1}}},
    {"DM_UE_TAA_UP",      1, {{TAAU, 1}}},   // the same upsampling with the game's own TAA doing it
    // P3R-Android: the texture streaming pool held at most at this many MB (Unreal 4's own scalability presets use 400 / 600 / 800 / 1000 for texture quality low to epic):
    // past it the streamer drops the top mips of the textures in view instead of keeping them, so the game's texture memory, and the host's images of it, stay smaller.
    // An 8 GB tablet (Lenovo TB710FU) was ended by Android's low-memory killer in Persona 3 Reload's school with the game at 2.5 GB and the replay's memory at 3.1 GB
    {"DM_UE_TEXPOOL_800", 1, {{TEXPOOL, 800}}},
    {"DM_UE_TEXPOOL_600", 1, {{TEXPOOL, 600}}},
    {"DM_UE_TEXPOOL_400", 1, {{TEXPOOL, 400}}},
    {"DM_UE_TEXPOOL_300", 1, {{TEXPOOL, 300}}},   // P3R-Android 1.1.3.21: the TB710FU's default (MemAvailable fell to 177 MiB at 400 in the dorm)
    // P3R-Android 1.1.3.28: the TB710FU's potato mode (playable to the end at the lowest quality). Later presets win where two set the same variable, so these come last.
    // Texture pool 200 MB: the game was still ended by Android's low-memory killer at 300 (game resident 2.0 GB + 1.25 GB swapped, MemAvailable 325 MiB)
    {"DM_UE_TEXPOOL_200", 1, {{TEXPOOL, 200}}},
    {"DM_UE_TEX_POTATO",  3, {{MIPB, 3}, {ANISO, 1}, {MIPLOD, 1}}},   // streamed textures an eighth of their size in each axis (the UI's are not streamed)
    {"DM_UE_SHADOW_POTATO", 4, {{SH_RES, 256}, {SH_CSM, 256}, {SH_CASC, 1}, {SH_SHDIST, 0.5}}},   // one cascade of 256 for half the distance
    // every optional effect off but eye adaptation (FX_MINIMAL's 0 there leaves Persona 3 Reload's exposure fixed: scenes too bright or too dark)
    {"DM_UE_FX_POTATO",   6, {{SSR, 0}, {DOF, 0}, {MBLUR, 0}, {AO, 0}, {SSS, 0}, {LFUNC, 0}}},
    {"DM_UE_RES_33",      4, {{DRMIN, 33}, {DRMAX, 33}, {DRMODE, 2}, {SCRPCT, 33}}},   // a third of the screen in each axis, upscaled by the game's TAA (the UI stays at the screen's size)
};
static void ue_gfx_tick(void) {
    static int tick, nred; static uint32_t orig[UE_CV_N][2]; static uint8_t have[UE_CV_N], applied[UE_CV_N]; static uint32_t last[UE_CV_N][2];
    // P3R-Android 1.1.3.42: the presets are read every 8 presents (getenv), the variables written at every present: a game that sets one every frame (a fight) had it
    // for 7 frames of 8. A value the game set over the host's is logged (at most 40 lines: which, when, to what)
    static int want[UE_CV_N], any; static double val[UE_CV_N]; static unsigned ngame;
    if (tick++ & 7) goto write;
    any = 0;
    for (int i = 0; i < UE_CV_N; i++) want[i] = 0;
    for (size_t k = 0; k < sizeof UE_PRESET / sizeof *UE_PRESET; k++) { const char *e = getenv(UE_PRESET[k].env);
        if (!e || atoi(e) != 1) continue;
        { static uint32_t seen; if (!(seen >> k & 1)) { seen |= 1u << k; LOG("main: Unreal graphics: preset %s is on", UE_PRESET[k].env); } }
        for (int j = 0; j < UE_PRESET[k].n; j++) { want[UE_PRESET[k].set[j].cv] = 1; val[UE_PRESET[k].set[j].cv] = UE_PRESET[k].set[j].v; any = 1; } }
    // Unreal's dynamic resolution by number, over the presets above (testing): DM_UE_DYNRES_MODE=0..2 r.DynamicRes.OperationMode, DM_UE_DYNRES_MIN / _MAX=<10..100> its screen percentages
    // the engine's temporal upsampling (testing): DM_UE_TAAU=0/1 r.TemporalAA.Upsampling (the TAA pass upscales to the output, the post effects after it run at the output's size),
    // DM_UE_UPSCALE_Q=0..5 r.Upscale.Quality (the spatial upscale after the post effects when TAAU is off)
    { const char *e = getenv("DM_UE_TAAU"); if (e && (*e == '0' || *e == '1') && !e[1]) { want[TAAU] = 1; val[TAAU] = *e - '0'; any = 1; }
      e = getenv("DM_UE_UPSCALE_Q"); if (e && *e >= '0' && *e <= '5' && !e[1]) { want[UPQ] = 1; val[UPQ] = *e - '0'; any = 1; } }
    { const char *e = getenv("DM_UE_DYNRES_MODE"); int pct;
      if (e && *e >= '0' && *e <= '2' && !e[1]) { want[DRMODE] = 1; val[DRMODE] = *e - '0'; any = 1; }
      e = getenv("DM_UE_DYNRES_MIN"); pct = e ? atoi(e) : 0; if (pct >= 10 && pct <= 100) { want[DRMIN] = 1; val[DRMIN] = pct; any = 1; }
      e = getenv("DM_UE_DYNRES_MAX"); pct = e ? atoi(e) : 0; if (pct >= 10 && pct <= 100) { want[DRMAX] = 1; val[DRMAX] = pct; any = 1; } }
write:
    if (!any) { int a = 0; for (int i = 0; i < UE_CV_N; i++) a |= applied[i]; if (!a) return; }
    uint8_t *base = NULL;
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) base = g_mod[i].base;
    if (!base) return;
    for (int i = 0; i < UE_CV_N; i++) {
        if (!want[i] && !applied[i]) continue;
        uint64_t off = dm_ue_cvar(UE_CV[i].name);
        if (!off && i == SCRPCT && want[i]) off = ue_cvar_rt(UE_CV[i].name);   // P3R-Android 1.1.3.43: found as the game runs
        if (!off) { if (want[i] && nred++ < 12) LOG("[RED] main: Unreal %s not found in main by the rewriter (ue_cvar.py NAMES; Prepare the game again): not applied", UE_CV[i].name); continue; }
        uint64_t v;
        if (!rd((uint64_t)(uintptr_t)(base + off + 0x10), &v, sizeof v) || !v) {   // not created yet
            static uint64_t told; if (want[i] && !(told >> i & 1)) { told |= 1ull << i; LOG("main: Unreal graphics: %s at main+%#llx has no value yet (%#llx): waiting", UE_CV[i].name, (unsigned long long)off, (unsigned long long)v); }
            continue; }
        for (int c = 0; c < 2; c++) {
            uint32_t *p = (uint32_t *)(uintptr_t)(v + 4 * (uint64_t)c), cur;
            if (!rd((uint64_t)(uintptr_t)p, &cur, sizeof cur)) continue;
            uint32_t tgt;
            if (i == SCRPCT && want[i] && !have[i]) {   // P3R-Android 1.1.3.43: found as the game runs: written only over a screen percentage's value (1 to 400), once checked
                static int bad; float fc; memcpy(&fc, &cur, 4);
                if (bad || !(fc >= 1.0f && fc <= 400.0f)) { if (!bad++) LOG("[RED] main: Unreal graphics: %s holds %g, not a screen percentage: the object found is not it, left alone", UE_CV[i].name, fc); continue; } }
            if (want[i]) { if (UE_CV[i].type == 'f') { float f = (float)val[i]; memcpy(&tgt, &f, 4); } else tgt = (uint32_t)(int32_t)val[i];
                if (!have[i] || (!applied[i] && c == 0)) { orig[i][0] = orig[i][1] = cur; have[i] = 1; } if (!have[i]) continue;
                if (UE_CV[i].type == 'c' && (int32_t)cur > 0 && (int32_t)cur <= (int32_t)tgt) {   // P3R-Android: a cap never raises the game's own value
                    static uint8_t said[2]; if (!said[c]) { said[c] = 1; LOG("main: Unreal graphics: %s (%s thread) is %d MB, at or under the cap of %d MB: left as it is", UE_CV[i].name, c ? "render" : "game", (int)cur, (int)tgt); }
                    continue; } }
            else { if (!have[i]) continue; tgt = orig[i][0]; }
            if (cur == tgt) continue;
            if (want[i] && applied[i] && last[i][c] == tgt && ngame++ < 40) {   // P3R-Android 1.1.3.42: the game wrote its own value over the host's
                float fc; memcpy(&fc, &cur, 4);
                LOG("main: Unreal graphics: the game set %s (%s thread) to %d / %g at present %d: written back (%u times so far)", UE_CV[i].name, c ? "render" : "game", (int)cur, fc, tick, ngame); }
            dm_guest_write_prepare(p, sizeof *p); __atomic_store_n(p, tgt, __ATOMIC_RELAXED);
            if (last[i][c] != tgt) { last[i][c] = tgt;
                float fo, ft; memcpy(&fo, &cur, 4); memcpy(&ft, &tgt, 4);
                LOG("main: Unreal graphics: %s (%s thread) %s %d / %g → %d / %g", UE_CV[i].name, c ? "render" : "game", want[i] ? "set" : "restored", (int)cur, fo, (int)tgt, ft); }
        }
        applied[i] = (uint8_t)want[i];
    }
}

// ue_texture_pool: r.Streaming.PoolSize, the megabytes Unreal's texture streamer keeps resident; past it the streamer drops the top mips of the textures in view. The game's
// device profile sets it (DRAGON QUEST VII Reimagined: 200 on the Switch, 1000 on Windows) and the streaming manager reads it again whenever it changes. The host raises a smaller
// value the game sets to the target, whenever the game sets it back; a larger one, or -1 (no pool size: the engine sizes its pool otherwise), stays. The profile key applies on the
// Mac; on iOS only DM_UE_TEXTURE_POOL turns it on (Documents/env.txt), until an iPhone run shows the memory fits. DM_UE_TEXTURE_POOL=0 leaves the game's value
void dm_ue_cvar_tick(void) {
    static int state = -1, target, nlog; static uint64_t obj_off; static const char *src;
    ue_gfx_tick();   // PEANUTS: the graphics presets (above)
    if (!state) return;
    if (state < 0) {
        state = 0;
        const char *e = getenv("DM_UE_TEXTURE_POOL");
        target = e ? atoi(e) : DM_GAME_UE_TEXTURE_POOL; src = e ? "DM_UE_TEXTURE_POOL" : "game profile ue_texture_pool";
        if (target <= 0) { if (DM_GAME_UE_TEXTURE_POOL) LOG("main: Unreal r.Streaming.PoolSize left as the game sets it (%s)", e ? src : "iOS without DM_UE_TEXTURE_POOL"); return; }
        obj_off = dm_ue_cvar("r.Streaming.PoolSize");
        if (!obj_off) { LOG("[RED] main: Unreal r.Streaming.PoolSize not found in main by the rewriter (ue_cvar.py; %s %d MB not applied)", src, target); return; }
        LOG("main: Unreal r.Streaming.PoolSize at main+%#llx, raised to %d MB (%s)", (unsigned long long)obj_off, target, src);
        state = 1;
    }
    uint8_t *base = NULL;
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) base = g_mod[i].base;
    uint64_t val;
    if (!base || !rd((uint64_t)(uintptr_t)(base + obj_off + 0x10), &val, sizeof val) || !val) return;   // not created yet
    for (int c = 0; c < 2; c++) {
        int32_t cur, *p = (int32_t *)(uintptr_t)(val + 4 * (uint64_t)c);
        if (!rd((uint64_t)(uintptr_t)p, &cur, sizeof cur) || cur <= 0 || cur >= target) continue;
        dm_guest_write_prepare(p, sizeof *p); __atomic_store_n(p, target, __ATOMIC_RELAXED);
        if (nlog < 8) { nlog++; LOG("main: Unreal r.Streaming.PoolSize (%s thread) %d → %d MB (%s)", c ? "render" : "game", cur, target, src); }
    }
}
