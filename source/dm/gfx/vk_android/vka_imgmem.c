// Image memory: small images share 64 MiB blocks instead of a VkDeviceMemory each (android/PORTING.md, NVN → Vulkan replay, Textures).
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
static int sharable(VkImage img, uint32_t type, const VkMemoryRequirements *mr, const VkMemoryDedicatedRequirements *known) {
    if (!VKA_ENV("DM_VK_IMGMEM", 1) || mr->size >= VKA_IMEM_MAX || mr->alignment > VKA_IMEM_MAX || type >= VK_MAX_MEMORY_TYPES || BLOCK > V.max_alloc
        || !vk.vkGetImageMemoryRequirements2) return 0;
    if (known)
        return !known->prefersDedicatedAllocation &&
               !known->requiresDedicatedAllocation;
    VkMemoryDedicatedRequirements dr = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 r2 = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dr};
    VkImageMemoryRequirementsInfo2 ri = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, NULL, img};
    vk.vkGetImageMemoryRequirements2(V.dev, &ri, &r2);
    return !dr.prefersDedicatedAllocation && !dr.requiresDedicatedAllocation;
}
// SEASONS RDR: DM_RDR_IMG_POOL=1 (read once, default 0). Images of 4 MiB or more took a dedicated allocation each on the replay thread (2.2 ms measured, 4 in one frame)
// and gave it back with vkFreeMemory. A dedicated allocation (VkMemoryDedicatedAllocateInfo) may only ever be bound to its own image, so with the switch an image whose
// driver does not require one gets a plain allocation instead, of its size rounded up to 64 KiB, and when the image goes the allocation is kept in a small cache (at most
// IP_N entries and IP_CAP bytes, oldest out first) for the next image of the same memory type whose size fits (the entry at most an eighth larger). The cache is emptied
// while MemAvailable is under IP_LOW_MB (read at most once a second). Memory the GPU wrote for the last image is bound to the next as it is: every new image's first
// use clears or uploads it (vka_tex.c img_first_use). Images the driver prefers dedicated lose that preference (compression may then not be used for them)
enum { IP_N = 64, IP_LOW_MB = 1536 };
#define IP_CAP (256ull << 20)
static struct { VkDeviceMemory dm; uint64_t size; uint32_t type; } g_ip[IP_N]; static int g_nip; static uint64_t g_ip_bytes, g_ip_hit, g_ip_miss, g_ip_kept, g_ip_freed;   // (under g_imu)
static int ip_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_RDR_IMG_POOL"); v = e && atoi(e) != 0; if (v) VLOG("DM_RDR_IMG_POOL: memory of large images kept for reuse (at most %d MiB)", (int)(IP_CAP >> 20)); } return v; }
long long rdr_mem_avail_mb(void);   // vka_dev.c
static int ip_low(void) { static _Atomic uint64_t next; static _Atomic int low; uint64_t t = now_ns();
    if (t >= atomic_load(&next)) { atomic_store(&next, t + 1000000000ull); long long av = rdr_mem_avail_mb(); atomic_store(&low, av >= 0 && av < IP_LOW_MB); } return atomic_load(&low); }
static int ded_required(VkImage img, const VkMemoryDedicatedRequirements *known) {
    if (known) return known->requiresDedicatedAllocation;
    if (!vk.vkGetImageMemoryRequirements2) return 0;
    VkMemoryDedicatedRequirements dr = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS};
    VkMemoryRequirements2 r2 = {VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, &dr};
    VkImageMemoryRequirementsInfo2 ri = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, NULL, img};
    vk.vkGetImageMemoryRequirements2(V.dev, &ri, &r2);
    return dr.requiresDedicatedAllocation;
}
static VkResult pooled(VkImage img, uint32_t type, const VkMemoryRequirements *mr, vka_imem *m) {   // memory from the cache, or a plain allocation that can go back to it
    uint64_t want = (mr->size + 0xFFFF) & ~0xFFFFull; VkDeviceMemory got = VK_NULL_HANDLE; uint64_t gsz = 0;
    pthread_mutex_lock(&g_imu);
    int bi = -1; for (int i = 0; i < g_nip; i++) if (g_ip[i].type == type && g_ip[i].size >= want && g_ip[i].size <= want + want / 8 && (bi < 0 || g_ip[i].size < g_ip[bi].size)) bi = i;
    if (bi >= 0) { got = g_ip[bi].dm; gsz = g_ip[bi].size; g_ip_bytes -= gsz; memmove(&g_ip[bi], &g_ip[bi + 1], (size_t)(g_nip - bi - 1) * sizeof g_ip[0]); g_nip--; }
    pthread_mutex_unlock(&g_imu);
    VkResult r;
    if (got && !(r = vk.vkBindImageMemory(V.dev, img, got, 0))) { m->dm = got; m->size = gsz; m->pool = 1; m->ptype = type; pthread_mutex_lock(&g_imu); g_ip_hit++; S.ded++; S.ded_bytes += gsz; pthread_mutex_unlock(&g_imu); return VK_SUCCESS; }
    if (got) vk.vkFreeMemory(V.dev, got, NULL);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = want, .memoryTypeIndex = type};
    if ((r = vk.vkAllocateMemory(V.dev, &ai, NULL, &m->dm))) { m->dm = VK_NULL_HANDLE; return r; }
    if ((r = vk.vkBindImageMemory(V.dev, img, m->dm, 0))) { vk.vkFreeMemory(V.dev, m->dm, NULL); m->dm = VK_NULL_HANDLE; return r; }
    m->size = want; m->pool = 1; m->ptype = type;
    pthread_mutex_lock(&g_imu); g_ip_miss++; S.ded++; S.ded_bytes += want; pthread_mutex_unlock(&g_imu);
    return VK_SUCCESS;
}
static int ip_keep(vka_imem *m) {   // 1 = m's allocation went into the cache (or freed with older ones); caller then forgets m
    int low = ip_low(); VkDeviceMemory gone[IP_N + 1]; int ng = 0, kept = 0;
    pthread_mutex_lock(&g_imu);
    S.ded--; S.ded_bytes -= m->size;
    if (low) { for (int i = 0; i < g_nip; i++) gone[ng++] = g_ip[i].dm; g_nip = 0; g_ip_bytes = 0; }
    else if (m->size <= IP_CAP) {
        while (g_nip && (g_nip == IP_N || g_ip_bytes + m->size > IP_CAP)) { gone[ng++] = g_ip[0].dm; g_ip_bytes -= g_ip[0].size; memmove(&g_ip[0], &g_ip[1], (size_t)(g_nip - 1) * sizeof g_ip[0]); g_nip--; }
        g_ip[g_nip].dm = m->dm; g_ip[g_nip].size = m->size; g_ip[g_nip].type = m->ptype; g_nip++; g_ip_bytes += m->size; g_ip_kept++; kept = 1;
    }
    if (!kept) gone[ng++] = m->dm;
    g_ip_freed += (uint64_t)ng;
    pthread_mutex_unlock(&g_imu);
    for (int i = 0; i < ng; i++) vk.vkFreeMemory(V.dev, gone[i], NULL);
    return 1;
}
void vka_imem_pool_stats(uint64_t *hit, uint64_t *miss, uint64_t *kept, uint64_t *freed, uint64_t *bytes) {
    pthread_mutex_lock(&g_imu); *hit = g_ip_hit; *miss = g_ip_miss; *kept = g_ip_kept; *freed = g_ip_freed; *bytes = g_ip_bytes; pthread_mutex_unlock(&g_imu);
}
static VkResult dedicated(VkImage img, uint32_t type, const VkMemoryRequirements *mr, vka_imem *m) {   // as before: one allocation for the image
    VkMemoryDedicatedAllocateInfo dai = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = img};
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &dai, .allocationSize = mr->size, .memoryTypeIndex = type};
    VkResult r;
    if ((r = vk.vkAllocateMemory(V.dev, &ai, NULL, &m->dm))) { m->dm = VK_NULL_HANDLE; return r; }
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
VkResult vka_imem_bind(VkImage img, uint32_t type, const VkMemoryRequirements *mr, const VkMemoryDedicatedRequirements *known, vka_imem *m) {
    memset(m, 0, sizeof *m);
    uint64_t rt = vka_rt_t(); int newblk = 0; VkResult rd;   // SEASONS RDR: VRT_BIND_HIT / VRT_BIND_BLOCK (the 64 MiB vkAllocateMemory only) / VRT_BIND_DED
    if (!sharable(img, type, mr, known)) { rd = ip_on() && !ded_required(img, known) ? pooled(img, type, mr, m) : dedicated(img, type, mr, m); vka_rt_add(VRT_BIND_DED, rt); return rd; }
    uint32_t n = (uint32_t)((mr->size + UNIT - 1) / UNIT), al = mr->alignment > UNIT ? (uint32_t)(mr->alignment / UNIT) : 1;
    if (al & (al - 1)) { rd = ip_on() && !ded_required(img, known) ? pooled(img, type, mr, m) : dedicated(img, type, mr, m); vka_rt_add(VRT_BIND_DED, rt); return rd; }   // (Vulkan alignments are powers of two)
    pthread_mutex_lock(&g_imu);
    int got = 0;
    for (iblock *b = g_blocks[type]; b && !got; b = b->next) got = take(b, n, al, mr, m);
    pthread_mutex_unlock(&g_imu);
    if (!got) {   // a new block, allocated without the lock; another thread may have added one meanwhile, which is tried first
        iblock *nb = calloc(1, sizeof *nb);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = BLOCK, .memoryTypeIndex = type};
        uint64_t ra = vka_rt_t();
        int ok = nb && vke_init(&nb->free, (uint32_t)(BLOCK / UNIT)) && !vk.vkAllocateMemory(V.dev, &ai, NULL, &nb->dm);
        if (ok) { vka_rt_add(VRT_BIND_BLOCK, ra); newblk = 1; }
        if (nb && !ok) nb->dm = VK_NULL_HANDLE;
        pthread_mutex_lock(&g_imu);
        for (iblock *b = g_blocks[type]; b && !got; b = b->next) got = take(b, n, al, mr, m);
        if (!got && ok) { nb->type = type; nb->next = g_blocks[type]; g_blocks[type] = nb; S.blocks++; got = take(nb, n, al, mr, m); nb = NULL; }
        if (!ok) S.fail++;
        pthread_mutex_unlock(&g_imu);
        if (nb) { if (nb->dm) vk.vkFreeMemory(V.dev, nb->dm, NULL); vke_fini(&nb->free); free(nb); }   // not needed (another thread's block had room) or not allocated
        if (!got) { uint64_t r0 = vka_rt_t(); rd = ip_on() && !ded_required(img, known) ? pooled(img, type, mr, m) : dedicated(img, type, mr, m); vka_rt_add(VRT_BIND_DED, r0); return rd; }   // the block could not be allocated: this image as before
    }
    VkResult r;
    if ((r = vk.vkBindImageMemory(V.dev, img, m->dm, m->off))) { vka_imem_free(m); return r; }
    if (!newblk) vka_rt_add(VRT_BIND_HIT, rt);   // (the lock, the first fit and the bind)
    return VK_SUCCESS;
}

// Zero-shared memory (vka_zshare.h; vka_tex.c "Zero-shared images"): the image is bound at offset 0 of the allocation its key names, made (size mr->size, type) at the key's
// first image. *fresh: 1 when this call made it (the caller counts its bytes once). VK_SUCCESS, or the Vulkan error with nothing bound (the caller binds the image as before).
// An image the driver requires a dedicated allocation for is refused (VK_ERROR_FEATURE_NOT_PRESENT): a dedicated allocation names one image
static vkz_tab Z;
VkResult vka_imem_bind_zero(VkImage img, uint32_t type, const VkMemoryRequirements *mr, const VkMemoryDedicatedRequirements *known, const void *key, uint32_t klen, vka_imem *m, int *fresh) {
    memset(m, 0, sizeof *m); *fresh = 0;
    if (klen > VKZ_KEY) return VK_ERROR_FEATURE_NOT_PRESENT;
    if (known) {
        if (known->requiresDedicatedAllocation)
            return VK_ERROR_FEATURE_NOT_PRESENT;
    } else if (vk.vkGetImageMemoryRequirements2) {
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
        if ((r = vk.vkAllocateMemory(V.dev, &ai, NULL, &dm))) return r;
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
uint64_t vka_imem_zbytes(void) { uint64_t b; pthread_mutex_lock(&g_imu); vkz_stats(&Z, NULL, NULL, &b, NULL); pthread_mutex_unlock(&g_imu); return b; }
uint64_t vka_imem_zbytes_nolock(void) { uint64_t b = 0; for (int i = 0; i < Z.n; i++) b += Z.e[i].size; return b; }   // (a log line's value, read without the lock)
void vka_imem_zowned(void) { pthread_mutex_lock(&g_imu); vkz_note_own(&Z); pthread_mutex_unlock(&g_imu); }

// The memory back (after vkDestroyImage of the image bound to it, once the GPU is done with it)
void vka_imem_free(vka_imem *m) {
    if (!m->dm) return;
    if (m->z) {   // a zero-shared allocation: freed with its last image
        pthread_mutex_lock(&g_imu); int last = vkz_unref(&Z, (uint64_t)(uintptr_t)m->dm); pthread_mutex_unlock(&g_imu);
        if (last < 0) VRED_ONCE("zero-shared image memory given back twice or never taken (left as it is)");
        if (last == 1) vk.vkFreeMemory(V.dev, m->dm, NULL);
        memset(m, 0, sizeof *m); return;
    }
    if (!m->blk && m->pool) { ip_keep(m); memset(m, 0, sizeof *m); return; }   // SEASONS RDR: DM_RDR_IMG_POOL (above)
    if (!m->blk) {
        vk.vkFreeMemory(V.dev, m->dm, NULL);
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
    if (Z.made) { uint64_t zi, za, zb, zs; vkz_stats(&Z, &zi, &za, &zb, &zs); size_t l = strlen(o);
        snprintf(o + l, n - l, "; zero-shared: %llu images in %llu allocations (%.0f MiB, %.0f MiB saved), %llu made their own", (unsigned long long)zi, (unsigned long long)za, zb / 1048576.0, zs / 1048576.0, (unsigned long long)Z.owned); }
    pthread_mutex_unlock(&g_imu);
}
// SEASONS RDR: DM_RDR_PREWARM_MEM (vka_dev.c rdr_prewarm_main, a nice-10 thread): up to want empty 64 MiB blocks for the memory type a sampled optimal-tiling
// RGBA8 texture takes (as img_create_ picks it), made before the first textures need them, so the first ones do not pay the block's vkAllocateMemory on the replay
// thread (23 ms measured). Allocated without g_imu, inserted under it, as vka_imem_bind does. vka_imem_free keeps empty blocks while another empty one of the type
// exists, so these stay until images use them. A texture whose type differs (another format or usage) does not use them. Returns the blocks made
int vka_imem_prewarm(int want) {
    if (want <= 0 || !VKA_ENV("DM_VK_IMGMEM", 1) || BLOCK > V.max_alloc) return 0;
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {256, 256, 1}, .mipLevels = 1,
        .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VkImage img; if (vk.vkCreateImage(V.dev, &ci, NULL, &img)) return 0;
    VkMemoryRequirements mr; vk.vkGetImageMemoryRequirements(V.dev, img, &mr); vk.vkDestroyImage(V.dev, img, NULL);
    uint32_t type = vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    if (type >= VK_MAX_MEMORY_TYPES) return 0;
    int made = 0;
    for (;;) {
        int empty = 0;
        pthread_mutex_lock(&g_imu); for (iblock *b = g_blocks[type]; b; b = b->next) empty += vke_empty(&b->free); pthread_mutex_unlock(&g_imu);
        if (empty >= want) break;
        iblock *nb = calloc(1, sizeof *nb); if (!nb) break;
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = BLOCK, .memoryTypeIndex = type};
        if (!vke_init(&nb->free, (uint32_t)(BLOCK / UNIT)) || vk.vkAllocateMemory(V.dev, &ai, NULL, &nb->dm)) { vke_fini(&nb->free); free(nb); break; }
        pthread_mutex_lock(&g_imu); nb->type = type; nb->next = g_blocks[type]; g_blocks[type] = nb; S.blocks++; pthread_mutex_unlock(&g_imu);
        made++;
    }
    return made;
}
uint64_t vka_imem_allocations(void) { pthread_mutex_lock(&g_imu); uint64_t c = S.blocks + S.ded + (uint64_t)Z.n; pthread_mutex_unlock(&g_imu); return c; }
#endif
