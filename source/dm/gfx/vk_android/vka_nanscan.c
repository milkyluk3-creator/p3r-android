// DM_VK_NANSCAN=1: a diagnostic that finds the pass that first writes NaN or infinite texels. After every render pass, each float colour attachment's level / layer is
// scanned by a compute shader (selftest/nanscan.comp) that counts NaN and infinite texels and keeps the first one's position; when the submission is done the completion
// thread logs each pass with any, with its frame, its place in the submission, the attachment (serial, format, size) and the vertex / fragment shaders of its draws.
// DM_VK_NANSCAN=2 also splits long passes to find the draw: the Vulkan pass is ended (and reopened by the next draw, its attachments loaded) after every
// DM_VK_NANSCAN_STEP draws (default 64), in passes into the image DM_VK_NANSCAN_SERIAL (default any), of the game's pass whose index is in DM_VK_NANSCAN_DRAWS=<from>-<to> (default all), at most MAXSPLIT times a submission,
// and only the scans after which an attachment has more NaN / infinite texels than at its previous scan in the submission are logged, with the pass's draw range.
// Bisect with a coarse step over the whole pass, then step 1 over the range it names. Costs a dispatch per attachment per pass (per split with 2): for finding a
// cause, not for play.
// DM_VK_TEX_STATS=<fragment shader key>[,…] (live, needs no DM_VK_NANSCAN): the first draw of each frame with one of those fragment shaders has level 0 of each sampled texture
// (each layer up to 6, a 3D texture whole) scanned before it with the same dispatch, which also counts per channel the texels with |c| > 1/1024 and keeps the largest |c|;
// the completion thread logs one `tex stats:` line per texture and layer: to see which input of a lit material is zero (missing light) without a capture. The encoder thread
// is off while it is set (the scans record on the replay thread). DM_VK_TEX_STATS_LINES (live, default 200) bounds the value lines; each texture's description line (with the fragment key) is logged once a value; a new value starts again
// DM_VK_TEX_STATS_DRAWS=<n> (live, default 1): the first n draws of each frame with such a fragment shader are scanned, not only the first.
// DM_VK_TEX_STATS_TABLE=<sb>,<base ub>:<word>,<bias ub>:<word>,<index ub>:<word>[/<word>…],<offset>[/<offset>…] (live): also the bindless textures the draw reads through
// a record table in a storage buffer, as agl / gsys lit materials do (Zelda: Ocarina of Time's 1e4d2630d24846d0: its lightmap and baked-occlusion handles). Per index word v
// (a fragment-stage uniform word: a guest uniform buffer, or a driver segment such as c0, read as vka_drv_fill writes it): the record is ((v & 0xFFFFF) + bias) << 5 bytes into the table when (v & 0xC0000000) == 0x80000000, else record 0 (the shader's
// fallback); the table starts at the storage binding's address plus (base & 63), base being the uniform word that holds the table's address (c0[84].x there); each
// offset's word is a combined handle: texture ID = low 20 bits, sampler ID = the rest. One `tex stats table:` line per draw and index (the record's eight words and the
// handles), then each texture not yet scanned this frame is scanned as an input, logged with binding 1000 + 100 × the index's place + the offset
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_selftest_spv.h"
#include <stdlib.h>
#include <string.h>
#include <math.h>

enum { NBATCH = 16, MAXR = 1024, NKEY = 8, MAXSPLIT = 256 };
typedef struct { uint32_t nan, inf, first, pad, nz[4], mx[4]; } res_t;   // nz, mx: per channel, texels with |c| > 1/1024 and the largest |c| (float bits)
typedef struct { uint64_t frame, serial; uint32_t pass, fmt, w, h, lv, layer, d0, ndraws, nkeys; uint64_t vs[NKEY], fs[NKEY]; int bind, tid; uint32_t dz; uint64_t stats; } rec_t;   // stats: DM_VK_TEX_STATS's fragment shader (0: a NaN scan)
typedef struct { rec_t r[MAXR]; int n; res_t *res; VkDeviceSize off; } batch_t;
static batch_t g_b[NBATCH]; static unsigned g_bi; static vka_span g_res;
static VkPipeline g_pipe, g_pipe3, g_fetch; static VkPipelineLayout g_lay; static VkDescriptorSetLayout g_dsl;
static uint32_t g_pass; static uint64_t g_pvs[NKEY], g_pfs[NKEY]; static uint32_t g_pn, g_pdraws, g_d0;   // g_pdraws: draws of the game's pass so far, g_d0: the segment's first
static uint64_t g_probe, g_from_frame; static uint32_t g_big; static int g_split, g_nsplit; static uint32_t g_step = 64, g_from, g_to = UINT32_MAX; static uint64_t g_only;
static _Atomic int g_lines; static int g_maxl = 200;
static uint32_t g_ts_gen = UINT32_MAX; static uint64_t g_ts_keys[NKEY], g_ts_last[NKEY]; static int g_ts_n; static _Atomic int g_ts_lines;   // DM_VK_TEX_STATS (replay thread)
static struct { uint64_t fs; int bind, tid; } g_ts_seen[512]; static int g_ts_nseen;   // DM_VK_TEX_STATS: descriptions logged

int vka_nan_on(void) {
    static int v = -1; if (v >= 0) return v;
    const char *e = getenv("DM_VK_NANSCAN"); v = e && atoi(e) > 0 && V.push_desc ? atoi(e) : 0;
    if (v >= 2) {
        const char *s = getenv("DM_VK_NANSCAN_STEP"), *r = getenv("DM_VK_NANSCAN_DRAWS"); if (s && atoi(s) > 0) g_step = (uint32_t)atoi(s);
        const char *o = getenv("DM_VK_NANSCAN_SERIAL"); if (o) g_only = strtoull(o, NULL, 10);
        if (r) { char *x; g_from = (uint32_t)strtoul(r, &x, 10); if (*x == '-') g_to = (uint32_t)strtoul(x + 1, NULL, 10); }
        VLOG("DM_VK_NANSCAN=2: passes split every %u draws in draws %u-%u of a pass%s, at most %d splits a submission", g_step, g_from, g_to, g_only ? " into DM_VK_NANSCAN_SERIAL" : "", MAXSPLIT);
    } else if (v) VLOG("DM_VK_NANSCAN: every pass's float attachments are scanned for NaN / infinite texels");
    float bf = (float)VKA_ENV_OPT("DM_VK_NANSCAN", "big", 0);   // finite texels above this count as infinite: values out of a shader's range
    if (v && bf > 0) { memcpy(&g_big, &bf, 4); VLOG("DM_VK_NANSCAN big=: texels above %g count as infinite", bf); }
    { int ml = (int)VKA_ENV_OPT("DM_VK_NANSCAN", "lines", 0); if (ml > 0) g_maxl = ml; }   // the lines logged in all (default 200)
    double ff = VKA_ENV_OPT("DM_VK_NANSCAN", "from", -1); if (v && ff >= 0) { g_from_frame = (uint64_t)ff; VLOG("DM_VK_NANSCAN from=: scans from frame %llu", (unsigned long long)g_from_frame); }
    return v;
}
// DM_VK_NANSCAN=2, after a draw: 1 = end the Vulkan pass now for a scan (the game's pass goes on)
int vka_nan_split(vka_img *const *ims, int n) {
    uint32_t i = g_pdraws;   // the draws of the game's pass so far
    if (i <= g_from || i > g_to || (i - g_from) % g_step) return 0;
    if (g_nsplit >= MAXSPLIT) { static _Atomic int n; if (!atomic_exchange(&n, 1)) VLOG("NaN scan: %d splits in one submission, no more in it (at draw %u of pass %u)", MAXSPLIT, i, g_pass); return 0; }
    if (g_only) { int k = 0; while (k < n && !(ims[k] && ims[k]->serial == g_only)) k++; if (k == n) return 0; }   // DM_VK_NANSCAN_SERIAL: only passes into that image
    g_nsplit++; g_split = 1; return 1;
}
static int ready(void) {
    static int st; if (st) return st > 0;
    st = -1;
    if (!vka_static((VkDeviceSize)NBATCH * MAXR * sizeof(res_t), V.sb_align, &g_res)) return 0;
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 2, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof SPV_NANSCAN_COMP, .pCode = SPV_NANSCAN_COMP};
    VkResult r;
    if ((r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_dsl)) || (r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_lay))) { VRED("NaN scan: %d", r); return 0; }
    for (int i = 0; i < 3; i++) {   // 2D-array views (attachments, 2D / cube inputs), 3D inputs, the ASTC check's fetch
        VkShaderModule m = VK_NULL_HANDLE;
        if (i == 1) { mi.codeSize = sizeof SPV_NANSCAN3_COMP; mi.pCode = SPV_NANSCAN3_COMP; }
        if (i == 2) { mi.codeSize = sizeof SPV_FETCH_COMP; mi.pCode = SPV_FETCH_COMP; }
        if ((r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m))) { VRED("NaN scan: %d", r); return 0; }
        VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = g_lay};
        r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, i == 2 ? &g_fetch : i ? &g_pipe3 : &g_pipe);
        vk.vkDestroyShaderModule(V.dev, m, NULL);
        if (r) { VRED("NaN scan pipeline: %d", r); return 0; }
    }
    for (int i = 0; i < NBATCH; i++) { g_b[i].res = (res_t *)(g_res.ptr + (size_t)i * MAXR * sizeof(res_t)); g_b[i].off = g_res.off + (VkDeviceSize)i * MAXR * sizeof(res_t); }
    st = 1; return 1;
}
void vka_nan_draw(uint64_t vs, uint64_t fs) {
    g_pdraws++;   // counted before the draw records: a draw skipped after this still has its index
    for (uint32_t i = 0; i < g_pn; i++) if (g_pvs[i] == vs && g_pfs[i] == fs) return;
    if (g_pn < NKEY) { g_pvs[g_pn] = vs; g_pfs[g_pn] = fs; g_pn++; }
}
uint64_t vka_frame(void);
// The ASTC check (once per run with DM_VK_NANSCAN): an 8x8 ASTC 4x4 texture of four void-extent (constant colour) blocks, sampled by the device and logged. A void-extent block's
// colour is UNORM16 when its bit 9 (dynamic range) is 0 and FP16 when it is 1 (ASTC specification, "Void-Extent Blocks")
static const uint16_t g_vcol[4][4] = {{0x1212, 0x1212, 0x1212, 0xffff}, {0x8000, 0x4000, 0xc000, 0x8000}, {0x3c00, 0x3800, 0x3400, 0x3c00}, {0xffff, 0x0000, 0xffff, 0xffff}};
static const int g_vhdr[4] = {0, 0, 1, 0};
static vka_span g_fetch_out; static int g_astc_state;   // 1 = recorded, report at the next commit
static void astc_report(void *arg) {
    (void)arg; const float *t = (const float *)g_fetch_out.ptr;
    for (int b = 0; b < 4; b++) {
        const float *v = t + 4 * ((b / 2) * 4 * 8 + (b % 2) * 4);   // the block's first texel in the 8x8 texture
        VLOG("NaN scan: ASTC check: void-extent block %d (%s, colour %04x %04x %04x %04x) samples as (%g, %g, %g, %g)", b, g_vhdr[b] ? "HDR: FP16" : "LDR: UNORM16",
             g_vcol[b][0], g_vcol[b][1], g_vcol[b][2], g_vcol[b][3], v[0], v[1], v[2], v[3]);
    }
}
static void astc_check(VkCommandBuffer cb) {
    static uint8_t blocks[4 * 16]; static tex_t t;
    for (int b = 0; b < 4; b++) {
        uint64_t lo = 0x1fc | (uint64_t)g_vhdr[b] << 9 | 3ull << 10 | 0xfffffffffffffull << 12, hi = 0;   // extent all ones: the whole texture
        for (int c = 0; c < 4; c++) hi |= (uint64_t)g_vcol[b][c] << (16 * c);
        memcpy(blocks + 16 * b, &lo, 8); memcpy(blocks + 16 * b + 8, &hi, 8);
    }
    memset(&t, 0, sizeof t);
    t.d.target = NVN_TEXTURE_TARGET_2D; t.d.format = 0x79; t.d.width = 8; t.d.height = 8; t.d.depth = 1; t.d.levels = 1; t.d.flags = NVN_TEXTURE_FLAGS_LINEAR; t.d.stride = 32;
    nvn_tex_layout(&t.d, &t.L); t.mem = blocks; t.serial = nvn_new_serial();
    vka_img *im = vka_tex_get(&t, cb);
    if (!im || !vka_static(64 * 16, V.sb_align, &g_fetch_out)) { VLOG("NaN scan: ASTC check: no test texture"); return; }
    memset(g_fetch_out.ptr, 0xff, 64 * 16);
    VkImageView v = vka_view(im, im->f.view, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1, NULL);
    if (!v) return;
    VkDescriptorImageInfo ii = {vka_samp_default(), v, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo bi = {g_fetch_out.buf, g_fetch_out.off, 64 * 16};
    VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi}};
    uint32_t pc[4] = {8, 8, 0, 0};
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_fetch);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_lay, 0, 2, wr); vka_dyn_invalidate();   // the draws' last push is no longer bound (vka_draw.c push_same)
    vk.vkCmdPushConstants(cb, g_lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vk.vkCmdDispatch(cb, 1, 1, 1);
    vka_barrier(cb);
    g_astc_state = 1;
}
// One dispatch: level lv, layer l0 of im into the batch's next result
static int scan_one(VkCommandBuffer cb, batch_t *b, vka_img *im, uint32_t lv, uint32_t l0, uint32_t pass, int bind, int tid, uint64_t stats) {
    if (b->n == MAXR) return 0;
    int v3 = im->d.target == NVN_TEXTURE_TARGET_3D;   // a whole level of a 3D texture (inputs only)
    VkImageView v = vka_view(im, im->f.view, v3 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_ASPECT_COLOR_BIT, lv, 1, v3 ? 0 : l0, 1, NULL);
    if (!v) return 0;
    uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1, dz = v3 ? (im->depth >> lv ? im->depth >> lv : 1) : 1;
    int k = b->n++;
    b->res[k] = (res_t){0, 0, 0xffffffffu, 0, {0}, {0}};
    b->r[k] = (rec_t){vka_frame(), im->serial, pass, (uint32_t)im->d.format, w, h, lv, l0, g_d0, g_pdraws, g_pn, {0}, {0}, bind, tid, dz, stats};
    memcpy(b->r[k].vs, g_pvs, sizeof g_pvs); memcpy(b->r[k].fs, g_pfs, sizeof g_pfs);
    VkDescriptorImageInfo ii = {vka_samp_default(), v, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo bi = {g_res.buf, b->off + (VkDeviceSize)k * sizeof(res_t), sizeof(res_t)};
    VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi}};
    // P3R-Android 1.1.3.36: big= only for colour formats of three or four channels. One- and two-channel float targets hold depths, distances and velocities, where values over
    // 1000 are right: Persona 3 Reload's RG16F 318x180 (compute 84791510b7baadb9) took 369 of 1.1.3.35's 400 lines in its first seconds, so the passes that mattered went unlogged
    VkFormat fv = im->f.vk; int few = fv == VK_FORMAT_R16_SFLOAT || fv == VK_FORMAT_R16G16_SFLOAT || fv == VK_FORMAT_R32_SFLOAT || fv == VK_FORMAT_R32G32_SFLOAT;
    uint32_t pc[4] = {w, h, v3 ? dz : 0, few ? 0u : g_big};   // 2D: layer 0 of the 2D-array view; g_big: DM_VK_NANSCAN big=
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, v3 ? g_pipe3 : g_pipe);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_lay, 0, 2, wr); vka_dyn_invalidate();   // the draws' last push is no longer bound (vka_draw.c push_same)
    vk.vkCmdPushConstants(cb, g_lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vk.vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, dz);
    return 1;
}
// DM_VK_NANSCAN_FS=<fragment shader key> (with DM_VK_NANSCAN=2): the first draw of each frame with that fragment shader has its sampled float textures scanned before it
// (every level and layer, outside the pass): which input holds NaN / infinite texels. 1 = this draw is one (the caller ends the pass and calls vka_nan_inputs)
int vka_nan_probe(uint64_t fs) {
    static uint64_t last = ~0ull; static int init; uint64_t key = g_probe;
    if (!init) { init = 1; const char *e = getenv("DM_VK_NANSCAN_FS"); if (e) g_probe = key = strtoull(e, NULL, 16); }
    if (!key || fs != key || last == vka_frame()) return 0;
    last = vka_frame(); return 1;
}
// DM_VK_TEX_STATS: 1 = set (its keys parsed again after each live change)
static int mc_on(void);   // P3R-Android 1.1.3.39 (below)
int vka_texstats_on(void) {
    uint32_t g = atomic_load_explicit(&vka_env_gen, memory_order_relaxed);
    if (g != g_ts_gen) {
        g_ts_gen = g; char b[256]; int n = 0;
        if (vka_env_str("DM_VK_TEX_STATS", b, sizeof b)) for (const char *q = b; *q && n < NKEY;) { char *e; unsigned long long k = strtoull(q, &e, 16); if (e == q) break; g_ts_keys[n++] = k; q = *e == ',' ? e + 1 : e; }
        static uint64_t prev[NKEY]; static int nprev = -1; int changed = n != nprev; for (int i = 0; !changed && i < n; i++) changed = prev[i] != g_ts_keys[i];
        if (changed) {
            memcpy(prev, g_ts_keys, sizeof prev); nprev = n; atomic_store(&g_ts_lines, 0); memset(g_ts_last, 0xff, sizeof g_ts_last); g_ts_nseen = 0;
            if (n) VLOG("tex stats: from frame %llu, the inputs of %d fragment shader(s) (first %016llx) are scanned before their first draw of each frame (DM_VK_TEX_STATS)", (unsigned long long)vka_frame(), n, (unsigned long long)g_ts_keys[0]);
        }
        g_ts_n = n;
    }
    return (g_ts_n > 0 || mc_on()) && V.push_desc;   // P3R-Android 1.1.3.39: and a Mark's capture (mc_on, below)
}
// DM_VK_TEX_STATS: 1 = this draw's fragment shader is one, its first draw this frame, and lines are left (the caller ends the pass and calls vka_nan_inputs)
// P3R-Android 1.1.3.35: DM_VK_TEX_STATS_EVERY=<frames> (live, default 1): a fragment shader's inputs are scanned in one frame of that many, so a whole run fits the line budget
// (the menu's "Test: find over-bright pixels" scans Persona 3 Reload's character materials every 450 frames); a Mark (vka_texstats_mark, the screenshot it takes) scans the next
// frame whatever the interval, gives 300 more lines, and describes each input again (its image's state, and whether its storage changed behind the dirty tracker: vka_tex_id_check)
static _Atomic int g_ts_force, g_ts_extra;
static int ts_limit(void) { return VKA_ENV("DM_VK_TEX_STATS_LINES", 200) + atomic_load(&g_ts_extra); }
// P3R-Android 1.1.3.39: a Mark's capture (DM_VK_MARK_CAPTURE, default 1). Floors, walls and buildings went missing in places (the school path, the Strip Mall's entrance)
// while the game still sent their draws (1,500 a frame there): either what they sample reads black (baked lighting, albedo) or what places them is wrong. So the two
// frames after a Mark have every draw of the scene's main pass (4 or more colour targets: Unreal's G-buffer) scanned, once per fragment shader, at most 48: a line for the
// draw (its shaders, vertex and instance counts), and the largest value of each channel of every texture its fragment and vertex stages read (vertex-stage inputs: binding
// 10000 + n; buffer textures there hold positions and per-object data), with each texture's description (its image's state). The stats stay on two frames more for the
// batch's report. Costs only at a Mark: the scans' dispatches and the encoder thread off for those frames
static _Atomic uint64_t g_mc_from, g_mc_until; static uint64_t g_mc_fs[64], g_mc_gen; static int g_mc_nfs;
enum { MC_SHADERS = 48 };
static int mc_on(void) { uint64_t u = atomic_load_explicit(&g_mc_until, memory_order_relaxed); return u && vka_frame() <= u; }
static void th_mark(uint64_t f);   // P3R-Android 1.1.3.41 (below)
void vka_texstats_mark(void) {
    atomic_fetch_add(&g_ts_force, 1); atomic_fetch_add(&g_ts_extra, 300);
    if (VKA_ENV("DM_VK_MARK_CAPTURE", 1) && V.push_desc) {
        uint64_t f = vka_frame() + 1; atomic_fetch_add(&g_ts_extra, 1600);
        atomic_store(&g_mc_until, f + 4); atomic_store(&g_mc_from, f);
        VLOG("mark capture: frames %llu-%llu: each draw of the scene's main pass scanned, once per fragment shader (at most %d): its textures' largest values, fragment and vertex stages", (unsigned long long)f, (unsigned long long)f + 1, MC_SHADERS);
        th_mark(f + 2);   // P3R-Android 1.1.3.41: the frame after the capture's two: its passes pictured (vka_th_pass, below)
    }
    if (g_ts_n > 0) VLOG("tex stats: a mark: the next draw of each scanned fragment shader has its inputs scanned (300 more lines)");
}
int vka_mc_frame(void) {   // P3R-Android 1.1.3.40: the capture's two frames (the depth-only pass's draws are logged then too, vka_draw.c)
    uint64_t f = vka_frame(), a = atomic_load_explicit(&g_mc_from, memory_order_relaxed);
    return a && f >= a && f <= a + 1;
}
int vka_texstats_probe_mc(uint64_t fs, int ncolor) {   // the replay thread, at a draw: 1 = scan this one (the caller ends the pass and scans its inputs)
    uint64_t f = vka_frame(), a = atomic_load_explicit(&g_mc_from, memory_order_relaxed);
    if (!a || f < a || f > a + 1 || ncolor < 4 || !V.push_desc || vka_enc_on()) return 0;
    if (atomic_load(&g_ts_lines) >= ts_limit()) return 0;
    if (g_mc_gen != a) { g_mc_gen = a; g_mc_nfs = 0; g_ts_nseen = 0; }
    for (int i = 0; i < g_mc_nfs; i++) if (g_mc_fs[i] == fs) return 0;
    if (g_mc_nfs >= MC_SHADERS) return 0;
    g_mc_fs[g_mc_nfs++] = fs; return 1;
}
int vka_texstats_probe(uint64_t fs) {
    if (!vka_texstats_on() || vka_enc_on() || atomic_load(&g_ts_lines) >= ts_limit()) return 0;
    static uint32_t ndr[NKEY];   // DM_VK_TEX_STATS_DRAWS (live, default 1): draws of this fragment shader scanned this frame so far
    static uint64_t samp[NKEY]; static int fgen[NKEY];   // P3R-Android 1.1.3.35: the last frame scanned, and the marks seen (DM_VK_TEX_STATS_EVERY, vka_texstats_mark)
    for (int i = 0; i < g_ts_n; i++) if (g_ts_keys[i] == fs) {
        if (g_ts_last[i] != vka_frame()) {
            uint64_t fr = vka_frame(); int every = VKA_ENV("DM_VK_TEX_STATS_EVERY", 1), fg = atomic_load(&g_ts_force), force = fg != fgen[i];
            fgen[i] = fg; g_ts_last[i] = fr;
            if (force) g_ts_nseen = 0;   // (each input described again: the descriptions dedupe per switch value)
            if (!force && every > 1 && samp[i] && fr - samp[i] < (uint64_t)every) { ndr[i] = UINT32_MAX; return 0; }   // (not this frame: none of its draws)
            samp[i] = fr; ndr[i] = 0;
        }
        if (ndr[i] == UINT32_MAX) return 0;
        if (ndr[i] >= (uint32_t)VKA_ENV("DM_VK_TEX_STATS_DRAWS", 1)) return 0;
        ndr[i]++; return 1;
    }
    return 0;
}
int vka_texstats_room(void) {   // counts a line only while below the limit, so a larger DM_VK_TEX_STATS_LINES set later gives room again
    int lim = ts_limit(), n = atomic_load(&g_ts_lines);   // P3R-Android 1.1.3.35: + the marks' lines
    while (n < lim) if (atomic_compare_exchange_weak(&g_ts_lines, &n, n + 1)) return 1;
    return 0;
}
// DM_VK_TEX_STATS: 1 = texture ID tid has not been scanned yet this frame (at most 256 a frame), noted now
int vka_texstats_table_new(int tid) {
    static uint64_t fr = ~0ull; static int seen[256], n;
    if (fr != vka_frame()) { fr = vka_frame(); n = 0; }
    for (int i = 0; i < n; i++) if (seen[i] == tid) return 0;
    if (n == 256) return 0;
    seen[n++] = tid; return 1;
}
// DM_VK_TEX_STATS: 1 = the first time this (fragment shader, binding, texture ID) is seen since the switch was set: its description line is logged once (no line budget;
// at most 512 a value)
int vka_texstats_desc_new(uint64_t fs, int bind, int tid) {
    for (int i = 0; i < g_ts_nseen; i++) if (g_ts_seen[i].fs == fs && g_ts_seen[i].bind == bind && g_ts_seen[i].tid == tid) return 0;
    if (g_ts_nseen == 512) return 0;
    g_ts_seen[g_ts_nseen].fs = fs; g_ts_seen[g_ts_nseen].bind = bind; g_ts_seen[g_ts_nseen].tid = tid; g_ts_nseen++; return 1;
}
void vka_nan_inputs(VkCommandBuffer cb, vka_img *const *ims, const int *binds, const int *tids, int n, uint64_t stats) {
    batch_t *b = &g_b[g_bi % NBATCH];
    if (!ready()) return;
    int any = 0;
    for (int i = 0; i < n; i++) {
        vka_img *im = ims[i];
        if (!im || im->f.kind != 0 || im->samples > 1 || !(im->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) continue;
        uint32_t nl = im->d.target == NVN_TEXTURE_TARGET_3D ? 1 : im->layers;
        uint32_t nlv = stats ? 1 : im->levels;   // DM_VK_TEX_STATS: level 0 only
        for (uint32_t lv = 0; lv < nlv && lv < 14; lv++) for (uint32_t l = 0; l < nl && l < 6; l++) any |= scan_one(cb, b, im, lv, l, g_pass, binds[i], tids[i], stats);
    }
    if (any) vka_barrier(cb);
    if (stats) return;
    static _Atomic int k; if (atomic_fetch_add(&k, 1) < 2) VLOG("NaN scan: frame %llu: %d inputs of fragment shader %016llx scanned before its first draw (only those with NaN / infinite texels are logged)", (unsigned long long)vka_frame(), n, (unsigned long long)g_probe);
}
// After a pass ends (its writes made visible by the caller's barrier): one dispatch per float colour attachment
void vka_nan_pass(VkCommandBuffer cb, vka_img *const *ims, const uint32_t *lvs, const uint32_t *l0s, int n) {
    batch_t *b = &g_b[g_bi % NBATCH];
    int split = g_split; g_split = 0;
    uint32_t pass = split ? g_pass : g_pass++;
    if (vka_frame() < g_from_frame) { g_pn = 0; g_pdraws = 0; g_d0 = 0; return; }   // DM_VK_NANSCAN from=: not yet
    if (!ready()) return;
    if (!g_astc_state) { g_astc_state = -1; astc_check(cb); }
    int any = 0;
    for (int i = 0; i < n; i++) {
        vka_img *im = ims[i];
        if (!im || im->f.kind != 0 || im->samples > 1 || im->d.target == NVN_TEXTURE_TARGET_3D || !(im->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || b->n == MAXR) continue;
        any |= scan_one(cb, b, im, lvs[i], l0s[i], pass, -1, 0, 0);
    }
    if (any) vka_barrier(cb);
    g_pn = 0;
    if (split) g_d0 = g_pdraws; else { g_pdraws = 0; g_d0 = 0; }
}
// After a dispatch (DM_VK_NANSCAN): its float storage images, level 0 (each layer up to 6, a 3D one whole), logged as a pass whose only shader is the compute shader (vertex 0)
void vka_nan_dispatch(VkCommandBuffer cb, uint64_t key, vka_img *const *ims, int n) {
    batch_t *b = &g_b[g_bi % NBATCH];
    if (vka_frame() < g_from_frame || !ready()) return;
    uint64_t pvs[NKEY], pfs[NKEY]; uint32_t pn = g_pn, pd = g_pdraws, d0 = g_d0; memcpy(pvs, g_pvs, sizeof pvs); memcpy(pfs, g_pfs, sizeof pfs);   // (an open game pass's draws: kept)
    g_pvs[0] = 0; g_pfs[0] = key; g_pn = 1; g_pdraws = 1; g_d0 = 0;
    int any = 0;
    for (int i = 0; i < n; i++) {
        vka_img *im = ims[i]; int dup = 0;
        for (int j = 0; j < i; j++) dup |= ims[j] == im;
        if (!im || dup || im->f.kind != 0 || im->samples > 1 || !(im->usage & VK_IMAGE_USAGE_SAMPLED_BIT)) continue;
        uint32_t nl = im->d.target == NVN_TEXTURE_TARGET_3D ? 1 : im->layers;
        for (uint32_t l = 0; l < nl && l < 6; l++) any |= scan_one(cb, b, im, 0, l, g_pass, -1, 0, 0);
    }
    if (any) vka_barrier(cb);
    memcpy(g_pvs, pvs, sizeof pvs); memcpy(g_pfs, pfs, sizeof pfs); g_pn = pn; g_pdraws = pd; g_d0 = d0;
}
static void report(void *arg) {
    batch_t *b = arg;
    for (int k = 0; k < b->n; k++) {
        const res_t *r = &b->res[k]; const rec_t *c = &b->r[k];
        if (c->stats) {   // DM_VK_TEX_STATS: every texture and layer, NaN or not
            if (!vka_texstats_room()) return;
            uint64_t nt = (uint64_t)c->w * c->h * (c->dz ? c->dz : 1); float mx[4]; memcpy(mx, r->mx, sizeof mx);
            char dims[32]; snprintf(dims, sizeof dims, c->dz ? "%ux%ux%u" : "%ux%u", c->w, c->h, c->dz);
            VLOG("tex stats: frame %llu fragment %016llx binding %d texture ID %d serial %llu (format %#x %s level 0 layer %u): %llu texels; above 1/1024 x %.1f%% y %.1f%% z %.1f%% w %.1f%%; max x %g y %g z %g w %g; %u NaN + %u infinite",
                 (unsigned long long)c->frame, (unsigned long long)c->stats, c->bind, c->tid, (unsigned long long)c->serial, c->fmt, dims, c->layer, (unsigned long long)nt,
                 100.0 * r->nz[0] / (double)nt, 100.0 * r->nz[1] / (double)nt, 100.0 * r->nz[2] / (double)nt, 100.0 * r->nz[3] / (double)nt, mx[0], mx[1], mx[2], mx[3], r->nan, r->inf);
            continue;
        }
        if (!r->nan && !r->inf) continue;
        if (c->bind >= 0) {
            if (atomic_fetch_add(&g_lines, 1) >= g_maxl) return;
            VLOG("NaN scan: frame %llu pass %u (fragment %016llx): input binding %d texture ID %d serial %llu (format %#x %ux%u level %u layer %u): %u NaN + %u infinite texels, first at (%u, %u)",
                 (unsigned long long)c->frame, c->pass, (unsigned long long)g_probe, c->bind, c->tid, (unsigned long long)c->serial, c->fmt, c->w, c->h, c->lv, c->layer, r->nan, r->inf, r->first & 0xffff, r->first >> 16);
            continue;
        }
        if (vka_nan_on() >= 2) {   // only where the count of this attachment grew since its previous scan in this submission
            int j = k - 1; while (j >= 0 && (b->r[j].serial != c->serial || b->r[j].lv != c->lv || b->r[j].layer != c->layer)) j--;
            if (j >= 0 && b->res[j].nan + b->res[j].inf >= r->nan + r->inf) continue;
        }
        if (atomic_fetch_add(&g_lines, 1) >= g_maxl) return;
        char keys[400] = ""; size_t o = 0;
        for (uint32_t i = 0; i < c->nkeys && o < sizeof keys - 40; i++) o += (size_t)snprintf(keys + o, sizeof keys - o, " %016llx/%016llx", (unsigned long long)c->vs[i], (unsigned long long)c->fs[i]);
        VLOG("NaN scan: frame %llu pass %u: %u NaN + %u infinite texels in serial %llu (format %#x %ux%u level %u layer %u), first at (%u, %u); draws %u-%u of the pass, vertex/fragment%s%s",
             (unsigned long long)c->frame, c->pass, r->nan, r->inf, (unsigned long long)c->serial, c->fmt, c->w, c->h, c->lv, c->layer, r->first & 0xffff, r->first >> 16, c->d0, c->ndraws, keys, c->nkeys == NKEY ? " …" : "");
    }
}
static void th_commit(uint64_t fence);   // P3R-Android 1.1.3.41 (below)
void vka_nan_commit(uint64_t fence) {   // the submission's batch is read when fence is done; the next submission starts a new batch
    batch_t *b = &g_b[g_bi % NBATCH];
    th_commit(fence);
    if (b->n) vka_after(fence, report, b);
    if (g_astc_state == 1) { g_astc_state = 2; vka_after(fence, astc_report, NULL); }
    g_bi++; g_b[g_bi % NBATCH].n = 0; g_pass = 0; g_nsplit = 0;
}
// P3R-Android 1.1.3.41: a Mark's pass pictures (DM_VK_MARK_PICTURES, default 1). 1.1.3.39's capture found every floor and wall draw at the Strip Mall with good textures and
// vertices, and 1.1.3.40's found their depth test right (GEQUAL against the depth-only pass's own image): what each pass leaves in the frame is the next question (the
// floor missing from the G-buffer, or there and then left unlit or painted over). So in the frame after the capture (th_mark: the Mark's frame + 3) every pass is logged
// in order (`mark pass #n`: its draws, its targets) and, after each pass and dispatch, each target of the scene's size (a colour or depth attachment 256 to 1280 wide; a
// dispatch's storage image 256 wide or more) is shrunk to 48x27 by a dispatch (selftest/thumb.comp) and logged when the GPU is done (`mark picture #n`: the values' range,
// then the pixels: 4 bytes each, a channel's |value| over the picture's largest, square-rooted, base64 in lines of four rows): the developer's view of the frame step by
// step (dm/tools/mark_pictures.py makes them PNG files). At most TH_MAX pictures and TH_LINES pass lines a Mark; costs one frame's dispatches at a Mark
enum { TH_W = 48, TH_H = 27, TH_PX = TH_W * TH_H, TH_MAX = 160, TH_LINES = 220 };
typedef struct { uint64_t frame, serial, vs, fs0, fs1; uint32_t seq, what, slot, fmt, vkf, w, h, lv, layer, draws, nfs; } th_t;   // what: 0 colour, 1 depth, 2 a dispatch's storage image
static th_t g_th[TH_MAX]; static int g_thn, g_th_sent; static vka_span g_thmem; static VkPipeline g_thpipe;
static _Atomic uint64_t g_th_frame; static uint32_t g_th_seq, g_th_lines, g_th_draws, g_th_nfs, g_th_ndepth; static uint64_t g_th_vs, g_th_fs[2];   // g_th_ndepth: 1.1.3.43
static void th_mark(uint64_t f) {
    if (!VKA_ENV("DM_VK_MARK_PICTURES", 1)) return;
    g_thn = g_th_sent = 0; g_th_seq = g_th_lines = g_th_draws = g_th_nfs = g_th_ndepth = 0; g_th_vs = g_th_fs[0] = g_th_fs[1] = 0;
    atomic_store(&g_th_frame, f);
    VLOG("mark pictures: frame %llu: each pass logged in order, and each target of the scene's size pictured after it (48x27, at most %d)", (unsigned long long)f, TH_MAX);
}
int vka_th_on(void) { uint64_t f = atomic_load_explicit(&g_th_frame, memory_order_relaxed); return f && vka_frame() == f; }
void vka_th_draw(uint64_t vs, uint64_t fs) {   // a draw of the open pass (the replay thread)
    if (!g_th_draws) g_th_vs = vs;
    g_th_draws++;
    for (uint32_t i = 0; i < g_th_nfs && i < 2; i++) if (g_th_fs[i] == fs) return;
    if (g_th_nfs < 2) g_th_fs[g_th_nfs] = fs;
    g_th_nfs++;
}
static int th_ready(void) {
    static int st; if (st) return st > 0;
    st = -1;
    if (!ready() || !vka_static((VkDeviceSize)TH_MAX * TH_PX * 8, V.sb_align, &g_thmem)) return 0;
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof SPV_THUMB_COMP, .pCode = SPV_THUMB_COMP};
    VkShaderModule m = VK_NULL_HANDLE; VkResult r;
    if ((r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m))) { VRED("mark pictures: shader %d", r); return 0; }
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = g_lay};
    r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_thpipe);
    vk.vkDestroyShaderModule(V.dev, m, NULL);
    if (r) { VRED("mark pictures: pipeline %d", r); return 0; }
    st = 1; return 1;
}
static int th_fits(const vka_img *im, uint32_t lv, int what) {   // what: 0 colour, 1 depth, 2 storage
    if (!im || im->samples > 1 || !(im->usage & VK_IMAGE_USAGE_SAMPLED_BIT) || im->d.target == NVN_TEXTURE_TARGET_3D || lv >= im->levels) return 0;
    if (what == 1 ? !(im->f.kind == 3 || im->f.kind == 5) : im->f.kind != 0) return 0;
    uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1;
    return w >= 256 && h >= 128 && (what == 2 || w <= 1280);
}
static int th_one(VkCommandBuffer cb, vka_img *im, uint32_t lv, uint32_t l0, uint32_t what, uint32_t slot) {
    if (g_thn >= TH_MAX) return 0;
    VkImageAspectFlags asp = what == 1 ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageView v = vka_view(im, what == 1 ? im->f.vk : im->f.view, VK_IMAGE_VIEW_TYPE_2D_ARRAY, asp, lv, 1, l0, 1, NULL);
    if (!v) return 0;
    uint32_t w = im->w >> lv ? im->w >> lv : 1, h = im->h >> lv ? im->h >> lv : 1;
    int k = g_thn++;
    g_th[k] = (th_t){vka_frame(), im->serial, g_th_vs, g_th_fs[0], g_th_fs[1], g_th_seq, what, slot, (uint32_t)im->d.format, (uint32_t)im->f.vk, w, h, lv, l0, g_th_draws, g_th_nfs};
    VkDescriptorImageInfo ii = {vka_samp_default(), v, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo bi = {g_thmem.buf, g_thmem.off + (VkDeviceSize)k * TH_PX * 8, TH_PX * 8};
    VkWriteDescriptorSet wr[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii},
                                  {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 1, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &bi}};
    uint32_t pc[4] = {w, h, 0, 0};
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_thpipe);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_lay, 0, 2, wr); vka_dyn_invalidate();   // the draws' last push is no longer bound (vka_draw.c push_same)
    vk.vkCmdPushConstants(cb, g_lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vk.vkCmdDispatch(cb, (TH_W + 7) / 8, (TH_H + 7) / 8, 1);
    return 1;
}
static size_t th_att(char *b, size_t n, const char *what, const vka_img *im, uint32_t lv) {
    if (!im) return (size_t)snprintf(b, n, " %s none", what);
    return (size_t)snprintf(b, n, " %s serial %llu (format %#x VkFormat %d %ux%u)", what, (unsigned long long)im->serial, (unsigned)im->d.format, (int)im->f.vk,
                            im->w >> lv ? im->w >> lv : 1, im->h >> lv ? im->h >> lv : 1);
}
static void th_line(const char *kind, vka_img *const *ims, const uint32_t *lvs, int n, vka_img *dim, uint32_t dlv, int dwrote) {
    if (g_th_lines >= TH_LINES) return;
    g_th_lines++;
    char t[900]; size_t o = 0;
    for (int i = 0; i < n && i < 8 && o < sizeof t - 120; i++) { char w[12]; snprintf(w, sizeof w, "c%d", i); o += th_att(t + o, sizeof t - o, w, ims[i], lvs ? lvs[i] : 0); }
    if (dim && o < sizeof t - 120) o += th_att(t + o, sizeof t - o, dwrote ? "depth (written)" : "depth", dim, dlv);
    VLOG("mark pass #%u frame %llu: %s, %u draws (vertex %016llx, fragment %016llx %016llx%s) into%s", g_th_seq, (unsigned long long)vka_frame(), kind, g_th_draws,
         (unsigned long long)g_th_vs, (unsigned long long)g_th_fs[0], (unsigned long long)g_th_fs[1], g_th_nfs > 2 ? " and more" : "", o ? t : " nothing pictured");
}
// After a pass ends (vka_draw.c vka_rp_end, its writes made visible by the pass-end barrier): the pass's line, and its targets pictured
void vka_th_pass(VkCommandBuffer cb, vka_img *const *ims, const uint32_t *lvs, const uint32_t *l0s, int n, vka_img *dim, uint32_t dlv, uint32_t dl0, int dwrote) {
    th_line("a pass", ims, lvs, n, dim, dlv, dwrote);
    int any = 0;
    if (th_ready()) {
        for (int i = 0; i < n; i++) if (th_fits(ims[i], lvs[i], 0)) any |= th_one(cb, ims[i], lvs[i], l0s[i], 0, (uint32_t)i);
        if (dim && dwrote && th_fits(dim, dlv, 1) && (n > 0 || g_th_ndepth++ < 24)) any |= th_one(cb, dim, dlv, dl0, 1, 0);   // (1.1.3.43: at most 24 of depth-only passes: a depth pass split draw by draw took 133 of the 160)
    }
    if (any) vka_barrier(cb);
    g_th_seq++; g_th_draws = 0; g_th_nfs = 0; g_th_vs = 0; g_th_fs[0] = g_th_fs[1] = 0;
}
// After a dispatch (vka_draw.c, after its barrier): its storage images of the scene's size pictured, as a pass whose only shader is the compute shader
void vka_th_dispatch(VkCommandBuffer cb, uint64_t key, vka_img *const *ims, int n) {
    uint32_t d = g_th_draws, nf = g_th_nfs; uint64_t vs = g_th_vs, f0 = g_th_fs[0], f1 = g_th_fs[1];   // (an open pass's draws: kept)
    g_th_draws = 1; g_th_nfs = 1; g_th_vs = 0; g_th_fs[0] = key; g_th_fs[1] = 0;
    th_line("a dispatch", ims, NULL, n, NULL, 0, 0);
    int any = 0;
    if (th_ready()) for (int i = 0; i < n; i++) {
        int dup = 0; for (int j = 0; j < i; j++) dup |= ims[j] == ims[i];
        if (!dup && th_fits(ims[i], 0, 2)) any |= th_one(cb, ims[i], 0, 0, 2, (uint32_t)i);
    }
    if (any) vka_barrier(cb);
    g_th_seq++; g_th_draws = d; g_th_nfs = nf; g_th_vs = vs; g_th_fs[0] = f0; g_th_fs[1] = f1;
}
static float th_half(uint16_t h) {
    uint32_t s = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 31, m = h & 1023, u;
    if (!e) { if (!m) u = s; else { e = 127 - 15 + 1; while (!(m & 1024)) { m <<= 1; e--; } m &= 1023; u = s | e << 23 | m << 13; } }
    else if (e == 31) u = s | 0x7f800000u | m << 13;
    else u = s | (e + 127 - 15) << 23 | m << 13;
    float f; memcpy(&f, &u, 4); return f;
}
static void th_report(void *arg) {
    uintptr_t a = (uintptr_t)arg; int from = (int)(a & 0xffff), to = (int)(a >> 16);
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static const char *what[3] = {"colour", "depth", "storage"};
    for (int k = from; k < to; k++) {
        const th_t *t = &g_th[k]; const uint32_t *px = (const uint32_t *)(g_thmem.ptr + (size_t)k * TH_PX * 8);
        float mx[4] = {0}, mn[4] = {0}; int bad = 0; double sum[4] = {0};
        static float v[TH_PX][4];
        for (int i = 0; i < TH_PX; i++) {
            v[i][0] = th_half((uint16_t)px[2 * i]); v[i][1] = th_half((uint16_t)(px[2 * i] >> 16)); v[i][2] = th_half((uint16_t)px[2 * i + 1]); v[i][3] = th_half((uint16_t)(px[2 * i + 1] >> 16));
            if (v[i][0] <= -59000.0f) { bad++; v[i][0] = v[i][1] = v[i][2] = v[i][3] = 0; continue; }
            for (int c = 0; c < 4; c++) { float f = v[i][c]; if (f > mx[c]) mx[c] = f; if (f < mn[c]) mn[c] = f; sum[c] += f; }
        }
        float sc[4];   // each channel over its own largest |value|: a channel that is all zero stays 0
        for (int c = 0; c < 4; c++) { float m = mx[c] > -mn[c] ? mx[c] : -mn[c]; sc[c] = m > 0 ? m : 1; }
        VLOG("mark picture #%d: pass #%u frame %llu, %s %u of the %s: serial %llu format %#x VkFormat %u %ux%u level %u layer %u (%u draws, vertex %016llx fragment %016llx %016llx); "
             "min %g %g %g %g, max %g %g %g %g, mean %g %g %g %g; %d cells NaN or infinite; 48x27, 4 bytes a pixel (sqrt of |value| / the channel's largest), base64, 4 rows a line",
             k, t->seq, (unsigned long long)t->frame, what[t->what], t->slot, t->what == 2 ? "dispatch" : "pass", (unsigned long long)t->serial, t->fmt, t->vkf, t->w, t->h, t->lv, t->layer, t->draws,
             (unsigned long long)t->vs, (unsigned long long)t->fs0, (unsigned long long)t->fs1, mn[0], mn[1], mn[2], mn[3], mx[0], mx[1], mx[2], mx[3],
             sum[0] / TH_PX, sum[1] / TH_PX, sum[2] / TH_PX, sum[3] / TH_PX, bad);
        for (int r = 0; r < TH_H; r += 4) {
            uint8_t raw[4 * TH_W * 4]; int nb = 0;
            for (int y = r; y < r + 4 && y < TH_H; y++) for (int x = 0; x < TH_W; x++) for (int c = 0; c < 4; c++) {
                float f = v[y * TH_W + x][c]; f = f < 0 ? -f : f; f = sqrtf(f / sc[c]); if (f > 1) f = 1;
                raw[nb++] = (uint8_t)(f * 255.0f + 0.5f);
            }
            char o[4 * (sizeof raw / 3 + 2) + 1]; int q = 0;
            for (int i = 0; i < nb; i += 3) {
                uint32_t w = (uint32_t)raw[i] << 16 | (i + 1 < nb ? (uint32_t)raw[i + 1] << 8 : 0) | (i + 2 < nb ? raw[i + 2] : 0);
                o[q++] = b64[w >> 18 & 63]; o[q++] = b64[w >> 12 & 63]; o[q++] = i + 1 < nb ? b64[w >> 6 & 63] : '='; o[q++] = i + 2 < nb ? b64[w & 63] : '=';
            }
            o[q] = 0;
            VLOG("mark picture #%d rows %d: %s", k, r, o);
        }
    }
}
static void th_commit(uint64_t fence) {   // the pictures recorded in this submission, logged when it is done
    if (g_thn > g_th_sent) { vka_after(fence, th_report, (void *)(uintptr_t)((uintptr_t)g_th_sent | (uintptr_t)g_thn << 16)); g_th_sent = g_thn; }
}
#endif
