// Image memory: small images share 64 MiB blocks instead of a VkDeviceMemory each (peanuts-docs/development/android/PORTING.md, NVN → Vulkan replay, Textures).
// Every image had a dedicated allocation of its own. Beside the placed pool segments (vka_mem.c) that runs into the device's maxMemoryAllocationCount: Mario Kart World's
// image allocations all failed from about 2,300 images on (beside 1,732 segments, "-2; 262 MiB in images", small images too), and Donkey Kong Bananza keeps about 7,200.
// The count problem is thousands of small images, so only an image under VKA_IMEM_MAX (4 MiB) whose memory requirements neither require nor prefer a dedicated allocation
// (VkMemoryDedicatedRequirements) takes space in a block of its memory type: exactly the 256-byte units its size needs, at its alignment, first fit (vka_extents.h). Larger
// images, the ones the driver wants dedicated, every image with DM_VK_IMGMEM=0, and an image whose block could not be allocated keep a dedicated allocation as before.
// Only optimal-tiling images live in the blocks, so bufferImageGranularity (which separates linear from optimal resources) does not apply between them.
// Memory overhead: block space no image uses is committed memory too (the "free in blocks" of the stats line), which matters to a game near the low-memory killer (Donkey Kong
// Bananza: 8.07 GB RSS, killed at about 9.2 GB); an earlier version rounded every image up to a power of two (a third more for mipped textures, up to half for 8-16 MiB ones).
// Lifetime: as before, an image's memory is given back in img_destroy, which runs once the GPU is done with the image (vka_after), after vkDestroyImage. A block with no image
// left is freed, except one empty block a memory type keeps for the next images. The 64 MiB vkAllocateMemory runs outside the lock (other threads' allocations and frees go on).
// Large never-written GPU-content images instead alias one zeroed allocation per create info (vka_imem_bind_zero; vka_tex.c "Zero-shared images")
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_extents.h"
#include "vka_zshare.h"
#include "vka_imgfam.h"   // image families (vka_imem_bind_fam)
#include <stdlib.h>

#define UNIT 256ull
#define BLOCK (64ull << 20)
#define VKA_IMEM_MAX (4ull << 20)            // images of at least 4 MiB keep their own allocation
typedef struct iblock { struct iblock *next; VkDeviceMemory dm; uint32_t type; vke_list free; } iblock;
static iblock *g_blocks[VK_MAX_MEMORY_TYPES];
static pthread_mutex_t g_imu = PTHREAD_MUTEX_INITIALIZER;
// Stats (under g_imu): blocks, images in blocks (count, units' bytes, the images' own sizes), dedicated allocations (count, bytes), blocks freed, block allocations that failed
static struct { uint64_t blocks, runs, run_bytes, req_bytes, ded, ded_bytes, freed, fail; } S;

// Shared memory for the image (it fits a block): 1, or 0 (a dedicated allocation)
static int sharable(VkImage img, uint32_t type, const VkMemoryRequirements *mr) {
    if (!VKA_ENV("DM_VK_IMGMEM", 1) || mr->size >= VKA_IMEM_MAX || mr->alignment > VKA_IMEM_MAX || type >= VK_MAX_MEMORY_TYPES || BLOCK > V.max_alloc
        || !vk.vkGetImageMemoryRequirements2) return 0;
    VkMemoryDedicatedRequirements dr = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 r2 = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dr};
    VkImageMemoryRequirementsInfo2 ri = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, NULL, img};
    vk.vkGetImageMemoryRequirements2(V.dev, &ri, &r2);
    return !dr.prefersDedicatedAllocation && !dr.requiresDedicatedAllocation;
}
// P3R-Android 1.1.3.29: DM_VK_IMG_RECYCLE_MB=<MiB> (default 0: off; the TB710FU's potato mode 128, restart). A large image's memory (one that takes no block: 4 MiB and over)
// is a plain allocation instead of a dedicated one, unless the driver requires dedicated, and kept when the image goes, for the next large image of its memory type that
// fits it (at most an eighth larger than it needs): Persona 3 Reload's menus and fights make the same full-screen render targets over and over, and making 40 of them took
// 224 ms on the replay thread, the driver allocating each one's memory (a menu open, TB710FU, 1.1.3.28). Kept at most the given size and 30 s, a quarter of it while RAM
// is under the image cache's reserve (vka_ram_low). An image's first use clears it (img_first_use, img_own), so a reused memory's old bytes are never seen
typedef struct { VkDeviceMemory dm; uint64_t size, t; uint32_t type; } irc_t;
enum { IRC_N = 128 };
#define IRC_AGE_NS (30ull * 1000000000ull)
static _Atomic uint64_t g_ialloc_ns, g_ialloc_n;   // 1.1.3.30: time in vkAllocateMemory for images (blocks, dedicated and plain allocations)
uint64_t vka_imem_alloc_ns(uint64_t *n) { if (n) *n = atomic_load(&g_ialloc_n); return atomic_load(&g_ialloc_ns); }
static irc_t g_irc[IRC_N]; static int g_nirc; static uint64_t g_irc_bytes;   // (under g_imu)
static uint64_t g_irc_hit, g_irc_miss, g_irc_hitb, g_irc_put, g_irc_freed, g_irc_freedb;   // (under g_imu)
int vka_ram_low(void);
static uint64_t irc_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static uint64_t irc_cap(void) {
    static int v = -1;
    if (v < 0) { int e = VKA_ENV("DM_VK_IMG_RECYCLE_MB", 0); v = e > 0 ? e : 0;
                 if (v) VLOG("image memory: large images' memory kept for reuse when they go, up to %d MiB for 30 s (DM_VK_IMG_RECYCLE_MB)", v); }
    return (uint64_t)v << 20;
}
static uint64_t irc_keep(void) { uint64_t c = irc_cap(); return vka_ram_low() ? c / 4 : c; }
static int irc_evict_locked(uint64_t keep, uint64_t now, VkDeviceMemory *out, int max) {   // aged entries, then the oldest past keep bytes (freed by the caller outside g_imu)
    int k = 0;
    for (int i = 0; i < g_nirc && k < max;) if (now - g_irc[i].t > IRC_AGE_NS) { out[k++] = g_irc[i].dm; g_irc_bytes -= g_irc[i].size; g_irc_freed++; g_irc_freedb += g_irc[i].size; g_irc[i] = g_irc[--g_nirc]; } else i++;
    while (g_irc_bytes > keep && g_nirc && k < max) {
        int o = 0; for (int i = 1; i < g_nirc; i++) if (g_irc[i].t < g_irc[o].t) o = i;
        out[k++] = g_irc[o].dm; g_irc_bytes -= g_irc[o].size; g_irc_freed++; g_irc_freedb += g_irc[o].size; g_irc[o] = g_irc[--g_nirc];
    }
    return k;
}
static void irc_free(VkDeviceMemory *v, int n) { for (int i = 0; i < n; i++) vk.vkFreeMemory(V.dev, v[i], NULL); }
static int irc_requires_dedicated(VkImage img) {
    if (!vk.vkGetImageMemoryRequirements2) return 1;
    VkMemoryDedicatedRequirements dr = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 r2 = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dr};
    VkImageMemoryRequirementsInfo2 ri = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, NULL, img};
    vk.vkGetImageMemoryRequirements2(V.dev, &ri, &r2);
    return dr.requiresDedicatedAllocation != 0;
}
static int irc_take(uint32_t type, uint64_t need, VkDeviceMemory *dm, uint64_t *size) {   // the smallest kept memory of the type that holds need bytes and is at most an eighth more
    VkDeviceMemory out[16]; int k, got = -1;
    pthread_mutex_lock(&g_imu);
    k = irc_evict_locked(irc_keep(), irc_now(), out, 16);
    for (int i = 0; i < g_nirc; i++) if (g_irc[i].type == type && g_irc[i].size >= need && g_irc[i].size <= need + need / 8 && (got < 0 || g_irc[i].size < g_irc[got].size)) got = i;
    if (got >= 0) { *dm = g_irc[got].dm; *size = g_irc[got].size; g_irc_bytes -= *size; g_irc[got] = g_irc[--g_nirc]; g_irc_hit++; g_irc_hitb += *size; } else g_irc_miss++;
    uint64_t h = g_irc_hit;
    pthread_mutex_unlock(&g_imu);
    irc_free(out, k);
    if (got >= 0 && (h <= 2 || !(h & 127))) { char b[200]; pthread_mutex_lock(&g_imu);
        snprintf(b, sizeof b, "%llu of %llu large images (%.0f MiB not allocated); %d kept now (%.0f MiB), %llu freed after 30 s or for RAM", (unsigned long long)g_irc_hit,
                 (unsigned long long)(g_irc_hit + g_irc_miss), g_irc_hitb / 1048576.0, g_nirc, g_irc_bytes / 1048576.0, (unsigned long long)g_irc_freed);
        pthread_mutex_unlock(&g_imu); VLOG("image memory reused: %s", b); }
    return got >= 0;
}
static int irc_put(VkDeviceMemory dm, uint64_t size, uint32_t type) {   // 1 = kept (the caller does not free it)
    if (!irc_cap() || size > irc_cap() / 2) return 0;
    uint64_t keep = irc_keep(); if (size > keep) return 0;
    VkDeviceMemory out[IRC_N + 1]; int k;
    pthread_mutex_lock(&g_imu);
    k = irc_evict_locked(keep - size, irc_now(), out, IRC_N);
    if (g_nirc == IRC_N) k += irc_evict_locked(0, irc_now(), out + k, 1);
    g_irc[g_nirc++] = (irc_t){dm, size, irc_now(), type}; g_irc_bytes += size; g_irc_put++;
    pthread_mutex_unlock(&g_imu);
    irc_free(out, k);
    return 1;
}
void vka_imem_recycle_trim(void) {   // the image cache's limit update (vka_tex.c): kept memory past 30 s, or over its share while RAM is low
    if (!irc_cap()) return;
    VkDeviceMemory out[IRC_N]; int k;
    pthread_mutex_lock(&g_imu); k = g_nirc ? irc_evict_locked(irc_keep(), irc_now(), out, IRC_N) : 0; pthread_mutex_unlock(&g_imu);
    irc_free(out, k);
}
static VkResult plain_reusable(VkImage img, uint32_t type, const VkMemoryRequirements *mr, vka_imem *m) {   // 1.1.3.29: kept memory, or a plain allocation that can be kept
    VkDeviceMemory dm = VK_NULL_HANDLE; uint64_t size = 0; VkResult r;
    if (irc_take(type, mr->size, &dm, &size)) {
        if (!vk.vkBindImageMemory(V.dev, img, dm, 0)) goto bound;
        vk.vkFreeMemory(V.dev, dm, NULL);
    }
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr->size, .memoryTypeIndex = type};
    if ((r = ({ uint64_t ia0_ = irc_now(); VkResult ir_ = vk.vkAllocateMemory(V.dev, &ai, NULL, &dm); atomic_fetch_add(&g_ialloc_ns, irc_now() - ia0_); atomic_fetch_add(&g_ialloc_n, 1); ir_; }))) return r;
    if ((r = vk.vkBindImageMemory(V.dev, img, dm, 0))) { vk.vkFreeMemory(V.dev, dm, NULL); return r; }
    size = mr->size;
bound:
    m->dm = dm; m->size = size; m->rc = 1; m->units = type;
    pthread_mutex_lock(&g_imu); S.ded++; S.ded_bytes += size; pthread_mutex_unlock(&g_imu);
    return VK_SUCCESS;
}
static VkResult dedicated(VkImage img, uint32_t type, const VkMemoryRequirements *mr, vka_imem *m) {   // as before: one allocation for the image
    if (irc_cap() && !irc_requires_dedicated(img) && plain_reusable(img, type, mr, m) == VK_SUCCESS) return VK_SUCCESS;   // P3R-Android 1.1.3.29 (above)
    memset(m, 0, sizeof *m);
    VkMemoryDedicatedAllocateInfo dai = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = img};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &dai, .allocationSize = mr->size, .memoryTypeIndex = type};
    VkResult r;
    if ((r = ({ uint64_t ia0_ = irc_now(); VkResult ir_ = vk.vkAllocateMemory(V.dev, &ai, NULL, &m->dm); atomic_fetch_add(&g_ialloc_ns, irc_now() - ia0_); atomic_fetch_add(&g_ialloc_n, 1); ir_; }))) { m->dm = VK_NULL_HANDLE; return r; }
    if ((r = vk.vkBindImageMemory(V.dev, img, m->dm, 0))) { vk.vkFreeMemory(V.dev, m->dm, NULL); m->dm = VK_NULL_HANDLE; return r; }
    m->size = mr->size;
    pthread_mutex_lock(&g_imu); S.ded++; S.ded_bytes += mr->size; pthread_mutex_unlock(&g_imu);
    return VK_SUCCESS;
}
static int take(iblock *b, uint32_t n, uint32_t al, const VkMemoryRequirements *mr, vka_imem *m) {   // n units of b (caller holds g_imu): 1, or 0 when they do not fit
    int64_t u = vke_alloc(&b->free, n, al);
    if (u < 0) return 0;
    S.runs++; S.run_bytes += n * UNIT; S.req_bytes += mr->size;
    m->dm = b->dm; m->off = (uint64_t)u * UNIT; m->blk = b; m->units = n; m->size = mr->size;
    return 1;
}

// The image's memory (type: the memory type the caller picked from mr's memoryTypeBits): space in a block, or a dedicated allocation as before; bound to the image.
// VK_SUCCESS, or the Vulkan error with nothing allocated
VkResult vka_imem_bind(VkImage img, uint32_t type, const VkMemoryRequirements *mr, vka_imem *m) {
    memset(m, 0, sizeof *m);
    if (!sharable(img, type, mr)) return dedicated(img, type, mr, m);
    uint32_t n = (uint32_t)((mr->size + UNIT - 1) / UNIT), al = mr->alignment > UNIT ? (uint32_t)(mr->alignment / UNIT) : 1;
    if (al & (al - 1)) return dedicated(img, type, mr, m);   // (Vulkan alignments are powers of two)
    pthread_mutex_lock(&g_imu);
    int got = 0;
    for (iblock *b = g_blocks[type]; b && !got; b = b->next) got = take(b, n, al, mr, m);
    pthread_mutex_unlock(&g_imu);
    if (!got) {   // a new block, allocated without the lock; another thread may have added one meanwhile, which is tried first
        iblock *nb = calloc(1, sizeof *nb);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = BLOCK, .memoryTypeIndex = type};
        int ok = nb && vke_init(&nb->free, (uint32_t)(BLOCK / UNIT)) && !({ uint64_t ia0_ = irc_now(); VkResult ir_ = vk.vkAllocateMemory(V.dev, &ai, NULL, &nb->dm); atomic_fetch_add(&g_ialloc_ns, irc_now() - ia0_); atomic_fetch_add(&g_ialloc_n, 1); ir_; });
        if (nb && !ok) nb->dm = VK_NULL_HANDLE;
        pthread_mutex_lock(&g_imu);
        for (iblock *b = g_blocks[type]; b && !got; b = b->next) got = take(b, n, al, mr, m);
        if (!got && ok) { nb->type = type; nb->next = g_blocks[type]; g_blocks[type] = nb; S.blocks++; got = take(nb, n, al, mr, m); nb = NULL; }
        if (!ok) S.fail++;
        pthread_mutex_unlock(&g_imu);
        if (nb) { if (nb->dm) vk.vkFreeMemory(V.dev, nb->dm, NULL); vke_fini(&nb->free); free(nb); }   // not needed (another thread's block had room) or not allocated
        if (!got) return dedicated(img, type, mr, m);   // the block could not be allocated: this image as before
    }
    VkResult r;
    if ((r = vk.vkBindImageMemory(V.dev, img, m->dm, m->off))) { vka_imem_free(m); return r; }
    return VK_SUCCESS;
}

// Zero-shared memory (vka_zshare.h; vka_tex.c "Zero-shared images"): the image is bound at offset 0 of the allocation its key names, made (size mr->size, type) at the key's
// first image. *fresh: 1 when this call made it (the caller counts its bytes once). VK_SUCCESS, or the Vulkan error with nothing bound (the caller binds the image as before).
// An image the driver requires a dedicated allocation for is refused (VK_ERROR_FEATURE_NOT_PRESENT): a dedicated allocation names one image
static vkz_tab Z;
VkResult vka_imem_bind_zero(VkImage img, uint32_t type, const VkMemoryRequirements *mr, const void *key, uint32_t klen, vka_imem *m, int *fresh) {
    memset(m, 0, sizeof *m); *fresh = 0;
    if (klen > VKZ_KEY) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (vk.vkGetImageMemoryRequirements2) {
        VkMemoryDedicatedRequirements dr = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
        VkMemoryRequirements2 r2 = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dr};
        VkImageMemoryRequirementsInfo2 ri = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, NULL, img};
        vk.vkGetImageMemoryRequirements2(V.dev, &ri, &r2);
        if (dr.requiresDedicatedAllocation) return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    pthread_mutex_lock(&g_imu);
    int i = vkz_ref(&Z, key, klen);
    VkDeviceMemory dm = i >= 0 ? (VkDeviceMemory)(uintptr_t)Z.e[i].h : VK_NULL_HANDLE;
    pthread_mutex_unlock(&g_imu);
    VkResult r;
    if (i < 0) {   // the key's first image: its allocation (callers hold vka_tex.c's table lock, so no other image of the key comes meanwhile)
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr->size, .memoryTypeIndex = type};
        if ((r = ({ uint64_t ia0_ = irc_now(); VkResult ir_ = vk.vkAllocateMemory(V.dev, &ai, NULL, &dm); atomic_fetch_add(&g_ialloc_ns, irc_now() - ia0_); atomic_fetch_add(&g_ialloc_n, 1); ir_; }))) return r;
        if ((r = vk.vkBindImageMemory(V.dev, img, dm, 0))) { vk.vkFreeMemory(V.dev, dm, NULL); return r; }
        pthread_mutex_lock(&g_imu); int k = vkz_add(&Z, key, klen, (uint64_t)(uintptr_t)dm, mr->size); pthread_mutex_unlock(&g_imu);
        if (k < 0) { m->dm = dm; return VK_SUCCESS; }   // no room in the table: the allocation is this image's own (size 0: freed outside the stats)
        *fresh = 1;
    } else if ((r = vk.vkBindImageMemory(V.dev, img, dm, 0))) {
        pthread_mutex_lock(&g_imu); vkz_unref(&Z, (uint64_t)(uintptr_t)dm); pthread_mutex_unlock(&g_imu);   // (not the last: the entry's other images hold it)
        return r;
    }
    m->dm = dm; m->size = mr->size; m->z = 1;
    return VK_SUCCESS;
}
// Image families (vka_imgfam.h; vka_tex.c img_create_, DM_VK_IMG_FAMILY): the image is bound at offset 0 of an allocation of its family key that holds mr->size bytes,
// or of a new one of cap bytes (cap >= mr->size: the family's largest declared description). *fresh: 1 when this call made it; *grew: the bytes this call allocated (the
// caller's vka_mem_grew). The allocation is zeroed whole at the first use of any of its images (vka_imem_fam_use), through a buffer over it made here.
// VK_SUCCESS, or the Vulkan error with nothing bound (the caller binds the image as before). An image the driver requires a dedicated allocation for is refused, as for
// zero-shared memory, and so is one whose key has no room in the table (decided before anything is allocated)
static vkif_heaps F;
static uint64_t g_fam_images, g_fam_saved, g_fam_zeroed, g_fam_own;   // (under g_imu) images bound to a family allocation they did not make and the bytes they would have taken; allocations zeroed whole; images cleared over their own extent
VkResult vka_imem_bind_fam(VkImage img, uint32_t type, const VkMemoryRequirements *mr, uint64_t cap, const void *key, uint32_t klen, vka_imem *m, int *fresh, uint64_t *grew) {
    memset(m, 0, sizeof *m); *fresh = 0; *grew = 0;
    if (klen > VKIF_KEY) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (vk.vkGetImageMemoryRequirements2) {
        VkMemoryDedicatedRequirements dr = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
        VkMemoryRequirements2 r2 = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dr};
        VkImageMemoryRequirementsInfo2 ri = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, NULL, img};
        vk.vkGetImageMemoryRequirements2(V.dev, &ri, &r2);
        if (dr.requiresDedicatedAllocation) return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    pthread_mutex_lock(&g_imu);
    int i; uint64_t size; int plan = vkif_bind_plan(&F, key, klen, mr->size, cap, &i, &size);
    VkDeviceMemory dm = plan == VKIF_JOIN ? (VkDeviceMemory)(uintptr_t)F.e[i].h : VK_NULL_HANDLE;
    pthread_mutex_unlock(&g_imu);
    if (plan == VKIF_FULL) return VK_ERROR_FEATURE_NOT_PRESENT;   // (the image's own memory, as before)
    VkResult r;
    if (plan == VKIF_NEW) {   // the family's first image, or larger than its allocations (callers hold vka_tex.c's table lock, so no other image of the key comes meanwhile)
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = size, .memoryTypeIndex = type};
        if ((r = ({ uint64_t ia0_ = irc_now(); VkResult ir_ = vk.vkAllocateMemory(V.dev, &ai, NULL, &dm); atomic_fetch_add(&g_ialloc_ns, irc_now() - ia0_); atomic_fetch_add(&g_ialloc_n, 1); ir_; }))) return r;
        if ((r = vk.vkBindImageMemory(V.dev, img, dm, 0))) { vk.vkFreeMemory(V.dev, dm, NULL); return r; }
        // the buffer the allocation is zeroed through at its first use (none: each image is cleared over its own extent where it reaches past the bytes cleared)
        VkBuffer zb = VK_NULL_HANDLE;
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size & ~3ull, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
        if (bi.size && !vk.vkCreateBuffer(V.dev, &bi, NULL, &zb)) {
            VkMemoryRequirements br; vk.vkGetBufferMemoryRequirements(V.dev, zb, &br);
            if (!(br.memoryTypeBits >> type & 1) || br.size > size || vk.vkBindBufferMemory(V.dev, zb, dm, 0)) { vk.vkDestroyBuffer(V.dev, zb, NULL); zb = VK_NULL_HANDLE; }
        } else zb = VK_NULL_HANDLE;
        pthread_mutex_lock(&g_imu); int k = vkif_heap_add(&F, key, klen, (uint64_t)(uintptr_t)dm, size); if (k >= 0) F.e[k].zb = (uint64_t)(uintptr_t)zb;
        if (k < 0) { S.ded++; S.ded_bytes += size; }   // (cannot happen: the plan saw room) the allocation is this image's own, counted as dedicated
        pthread_mutex_unlock(&g_imu);
        *grew = size;
        if (k < 0) { if (zb) vk.vkDestroyBuffer(V.dev, zb, NULL); m->dm = dm; m->size = size; return VK_SUCCESS; }
        *fresh = 1;
    } else if ((r = vk.vkBindImageMemory(V.dev, img, dm, 0))) {
        pthread_mutex_lock(&g_imu); vkif_bind_fail(&F, (uint64_t)(uintptr_t)dm); pthread_mutex_unlock(&g_imu);
        return r;
    } else { pthread_mutex_lock(&g_imu); g_fam_images++; g_fam_saved += mr->size; pthread_mutex_unlock(&g_imu); }
    m->dm = dm; m->size = mr->size; m->fam = 1;
    return VK_SUCCESS;
}
// A family image's first use (vka_tex.c img_first_use): VKIF_USE_ALL with the buffer and bytes to zero (the whole allocation), VKIF_USE_OWN or VKIF_USE_KEEP
int vka_imem_fam_use(const vka_imem *m, VkBuffer *zb, uint64_t *zn) {
    *zb = VK_NULL_HANDLE; *zn = 0;
    pthread_mutex_lock(&g_imu);
    int i = vkif_heap_at(&F, (uint64_t)(uintptr_t)m->dm), u;
    uint64_t b = i >= 0 ? F.e[i].zb : 0;
    u = vkif_heap_use(&F, (uint64_t)(uintptr_t)m->dm, m->size, b != 0);
    if (u == VKIF_USE_ALL) { *zb = (VkBuffer)(uintptr_t)b; *zn = F.e[i].size & ~3ull; g_fam_zeroed++; }
    else if (u == VKIF_USE_OWN) g_fam_own++;
    pthread_mutex_unlock(&g_imu);
    return u;
}
// bytes of the zero-shared and family allocations (each counted once, not by its images)
uint64_t vka_imem_zbytes(void) { uint64_t b; pthread_mutex_lock(&g_imu); vkz_stats(&Z, NULL, NULL, &b, NULL); b += F.bytes; pthread_mutex_unlock(&g_imu); return b; }
uint64_t vka_imem_zbytes_nolock(void) { uint64_t b = F.bytes; for (int i = 0; i < Z.n; i++) b += Z.e[i].size; return b; }   // (a log line's value, read without the lock)
void vka_imem_zowned(void) { pthread_mutex_lock(&g_imu); vkz_note_own(&Z); pthread_mutex_unlock(&g_imu); }

// The memory back (after vkDestroyImage of the image bound to it, once the GPU is done with it)
void vka_imem_free(vka_imem *m) {
    if (!m->dm) return;
    if (m->fam) {   // a family allocation (vka_imem_bind_fam): freed with its last image
        uint64_t zb; pthread_mutex_lock(&g_imu); int last = vkif_heap_unref(&F, (uint64_t)(uintptr_t)m->dm, &zb); pthread_mutex_unlock(&g_imu);
        if (last < 0) VRED_ONCE("family image memory given back twice or never taken (left as it is)");
        if (last == 1) { if (zb) vk.vkDestroyBuffer(V.dev, (VkBuffer)(uintptr_t)zb, NULL); vk.vkFreeMemory(V.dev, m->dm, NULL); }
        memset(m, 0, sizeof *m); return;
    }
    if (m->z) {   // a zero-shared allocation: freed with its last image
        pthread_mutex_lock(&g_imu); int last = vkz_unref(&Z, (uint64_t)(uintptr_t)m->dm); pthread_mutex_unlock(&g_imu);
        if (last < 0) VRED_ONCE("zero-shared image memory given back twice or never taken (left as it is)");
        if (last == 1) vk.vkFreeMemory(V.dev, m->dm, NULL);
        memset(m, 0, sizeof *m); return;
    }
    if (!m->blk) {
        if (!(m->rc && irc_put(m->dm, m->size, m->units))) vk.vkFreeMemory(V.dev, m->dm, NULL);   // P3R-Android 1.1.3.29: a large image's plain allocation kept for reuse (irc_put)
        if (m->size) { pthread_mutex_lock(&g_imu); S.ded--; S.ded_bytes -= m->size; pthread_mutex_unlock(&g_imu); }   // (size 0: an allocation made elsewhere, vka_framegen.c)
        memset(m, 0, sizeof *m); return;
    }
    iblock *b = m->blk, *gone = NULL;
    pthread_mutex_lock(&g_imu);
    int fr = vke_free(&b->free, (uint32_t)(m->off / UNIT), m->units);
    if (fr == -2) VRED_ONCE("image memory block: units %llu+%u given back twice or never given (left as they are)", (unsigned long long)(m->off / UNIT), m->units);
    else if (fr) { VRED_ONCE("image memory block: free extent list not grown, %u units lost to reuse until the block empties", m->units); b->free.used -= m->units; }   // still counted free: the block can be released
    if (fr != -2) { S.runs--; S.run_bytes -= m->units * UNIT; S.req_bytes -= m->size; }   // a bad free was never a run
    if (vke_empty(&b->free)) {   // freed unless it is the memory type's only empty block
        int empties = 0; for (iblock *x = g_blocks[b->type]; x; x = x->next) empties += vke_empty(&x->free);
        if (empties > 1) {
            for (iblock **p = &g_blocks[b->type]; *p; p = &(*p)->next) if (*p == b) { *p = b->next; break; }
            gone = b; S.blocks--; S.freed++;
        }
    }
    pthread_mutex_unlock(&g_imu);
    if (gone) { vk.vkFreeMemory(V.dev, gone->dm, NULL); vke_fini(&gone->free); free(gone); }
    memset(m, 0, sizeof *m);
}

// For the stats line: the blocks, the bytes the images in them take, what rounding to units and the blocks' free space leave unused, the dedicated allocations
void vka_imem_stats(char *o, size_t n) {
    pthread_mutex_lock(&g_imu);
    snprintf(o, n, "image memory: %llu blocks (%.0f MiB, %llu freed), used %.1f MiB by %llu images (wasted %.2f MiB rounding to units, %.1f MiB free in blocks), %llu dedicated (%.0f MiB)",
             (unsigned long long)S.blocks, S.blocks * (double)BLOCK / 1048576.0, (unsigned long long)S.freed, S.req_bytes / 1048576.0, (unsigned long long)S.runs,
             (S.run_bytes - S.req_bytes) / 1048576.0, (S.blocks * (double)BLOCK - S.run_bytes) / 1048576.0, (unsigned long long)S.ded, S.ded_bytes / 1048576.0);
    if (S.fail) { size_t l = strlen(o); snprintf(o + l, n - l, "; %llu block allocations failed (those images dedicated)", (unsigned long long)S.fail); }
    if (g_irc_hit + g_irc_miss) { size_t l = strlen(o);   // P3R-Android 1.1.3.29 (DM_VK_IMG_RECYCLE_MB)
        snprintf(o + l, n - l, "; large images' memory reused %llu of %llu (%.0f MiB not allocated), %d kept (%.0f MiB)", (unsigned long long)g_irc_hit, (unsigned long long)(g_irc_hit + g_irc_miss),
                 g_irc_hitb / 1048576.0, g_nirc, g_irc_bytes / 1048576.0); }
    if (Z.made) { uint64_t zi, za, zb, zs; vkz_stats(&Z, &zi, &za, &zb, &zs); size_t l = strlen(o);
        snprintf(o + l, n - l, "; zero-shared: %llu images in %llu allocations (%.0f MiB, %.0f MiB saved), %llu made their own", (unsigned long long)zi, (unsigned long long)za, zb / 1048576.0, zs / 1048576.0, (unsigned long long)Z.owned); }
    if (F.n || g_fam_images) { size_t l = strlen(o);   // image families (DM_VK_IMG_FAMILY): the A/B's figures
        snprintf(o + l, n - l, "; image families: %d allocations (%.0f MiB), %llu images bound to one they did not make (%.0f MiB they would have taken), %llu allocations zeroed whole, %llu images cleared over their own extent", F.n, F.bytes / 1048576.0,
                 (unsigned long long)g_fam_images, g_fam_saved / 1048576.0, (unsigned long long)g_fam_zeroed, (unsigned long long)g_fam_own); }
    pthread_mutex_unlock(&g_imu);
}
uint64_t vka_imem_allocations(void) { pthread_mutex_lock(&g_imu); uint64_t c = S.blocks + S.ded + (uint64_t)Z.n + (uint64_t)F.n; pthread_mutex_unlock(&g_imu); return c; }
#endif
