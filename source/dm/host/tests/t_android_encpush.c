// SEASONS RDR [engine] (SZNSxAtlas L, review item 2): host mock of the command encoder's vkCmdPushDescriptorSetKHR record (vka_enc.c e_vkCmdPushDescriptorSetKHR and
// its consumer case), to decide whether a compact sparse record is worth implementing. Two real threads, a single-producer / single-consumer byte ring as vka_enc.c's,
// the same workload replayed through:
//   GENERIC: the current record (a copy of vka_enc.c:369-381): sizing loop, the whole VkWriteDescriptorSet array copied (64 bytes a write), the infos copied, three
//            pointers fixed up a write; the consumer hands the array to the driver as it is
//   COMPACT: 16 bytes a write (binding, element, count, type) and the infos; the consumer rebuilds the VkWriteDescriptorSet array on its stack before the driver call
// The "driver" reads every field of every write and info (a checksum) and, in the check pass, compares each emitted write with the one the producer was given (exact).
// Reported: bytes a push in the ring, producer and consumer CPU a push (CLOCK_THREAD_CPUTIME_ID), their sum, wall time. Workload: RDR-like pushes after PUSH_DELTA
// (1-6 writes, mostly combined image samplers and uniform buffers, some storage buffers and texel buffers).
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vulkan/vulkan_core.h>

#define A8(n) (((size_t)(n) + 7) & ~(size_t)7)
enum { RING = 1 << 22, NPUSH = 200000, MAXW = 8 };
static uint8_t *g_ring; static _Atomic uint64_t g_head, g_tail;   // bytes produced / consumed (monotonic)
static int g_check; static uint64_t g_sum; static long g_bad;
typedef struct { uint32_t n; VkWriteDescriptorSet w[MAXW]; VkDescriptorImageInfo ii[MAXW]; VkDescriptorBufferInfo bi[MAXW]; VkBufferView tv[MAXW]; } push_t;
static push_t *g_in;   // the workload (what the producer is given; the check compares with it)

static void *ring_alloc(size_t n) {   // contiguous n bytes (wrap by restarting at 0 with a skip marker), waiting for the consumer
    uint64_t h = atomic_load_explicit(&g_head, memory_order_relaxed), off = h % RING;
    if (off + n + 8 > RING) { *(uint32_t *)(g_ring + off) = 0xFFFFFFFFu; h += RING - off; off = 0; }
    while (h + n + 8 - atomic_load_explicit(&g_tail, memory_order_acquire) > RING) sched_yield();
    atomic_store_explicit(&g_head, h, memory_order_relaxed);   // (the skip, if any, published with the record)
    return g_ring + off;
}
static void ring_commit(size_t n) { atomic_store_explicit(&g_head, atomic_load_explicit(&g_head, memory_order_relaxed) + n, memory_order_release); }

static int is_img(VkDescriptorType t) { return t == VK_DESCRIPTOR_TYPE_SAMPLER || t == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || t == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || t == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE || t == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT; }
static int is_texel(VkDescriptorType t) { return t == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || t == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER; }
static const void *info_of(const VkWriteDescriptorSet *w, size_t *n) {
    if (is_img(w->descriptorType)) { *n = w->descriptorCount * sizeof(VkDescriptorImageInfo); return w->pImageInfo; }
    if (is_texel(w->descriptorType)) { *n = w->descriptorCount * sizeof(VkBufferView); return w->pTexelBufferView; }
    *n = w->descriptorCount * sizeof(VkDescriptorBufferInfo); return w->pBufferInfo;
}
static inline uint8_t *cpy(uint8_t **at, const void *src, size_t n) { uint8_t *d = *at; if (n) memcpy(d, src, n); *at += A8(n); return d; }

// ---- the driver: reads everything it is given; the check pass compares with the producer's input ----
static void driver(uint32_t idx, uint32_t n, const VkWriteDescriptorSet *w) {
    uint64_t s = n;
    for (uint32_t k = 0; k < n; k++) {
        s += w[k].dstBinding * 31u + w[k].dstArrayElement * 7u + w[k].descriptorCount + (uint64_t)w[k].descriptorType;
        size_t sz; const uint64_t *p = info_of(&w[k], &sz); for (size_t i = 0; i < sz / 8; i++) s += p[i];
    }
    g_sum += s;
    if (g_check) {
        const push_t *e = &g_in[idx]; if (n != e->n) { g_bad++; return; }
        for (uint32_t k = 0; k < n; k++) {
            const VkWriteDescriptorSet *a = &w[k], *b = &e->w[k];
            if (a->sType != b->sType || a->pNext || a->dstSet != b->dstSet || a->dstBinding != b->dstBinding || a->dstArrayElement != b->dstArrayElement || a->descriptorCount != b->descriptorCount || a->descriptorType != b->descriptorType) { g_bad++; return; }
            size_t sa, sb; const void *pa = info_of(a, &sa), *pb = info_of(b, &sb); if (sa != sb || memcmp(pa, pb, sa)) { g_bad++; return; }
            if ((a->pImageInfo != NULL) != is_img(a->descriptorType) || (a->pTexelBufferView != NULL) != is_texel(a->descriptorType)) { g_bad++; return; }
        }
    }
}

// ---- GENERIC (vka_enc.c today) ----
typedef struct { uint32_t id, size, idx, n; VkWriteDescriptorSet *w; } r_push;
static void gen_produce(uint32_t idx, uint32_t n, const VkWriteDescriptorSet *w) {
    size_t extra = A8(n * sizeof *w);
    for (uint32_t k = 0; k < n; k++) { size_t sz; info_of(&w[k], &sz); extra += A8(sz); }
    size_t tot = A8(sizeof(r_push)) + extra; r_push *r = ring_alloc(tot); uint8_t *at = (uint8_t *)r + A8(sizeof(r_push));
    r->id = 1; r->size = (uint32_t)tot; r->idx = idx; r->n = n;
    VkWriteDescriptorSet *ww = (VkWriteDescriptorSet *)cpy(&at, w, n * sizeof *w); r->w = ww;
    for (uint32_t k = 0; k < n; k++) {
        size_t sz; const void *src = info_of(&w[k], &sz); void *p = cpy(&at, src, sz);
        ww[k].pImageInfo = NULL; ww[k].pBufferInfo = NULL; ww[k].pTexelBufferView = NULL;
        if (is_img(w[k].descriptorType)) ww[k].pImageInfo = p; else if (is_texel(w[k].descriptorType)) ww[k].pTexelBufferView = p; else ww[k].pBufferInfo = p;
    }
    ring_commit(tot);
}
static size_t gen_consume(const uint8_t *h) { const r_push *r = (const r_push *)h; driver(r->idx, r->n, r->w); return r->size; }

// ---- COMPACT ----
typedef struct { uint32_t binding, elem, count, type; } cw_t;   // 16 bytes a write; its infos follow the header array, each 8-aligned
typedef struct { uint32_t id, size, idx, n; VkDescriptorSet set; } r_cpush;
static void cmp_produce(uint32_t idx, uint32_t n, const VkWriteDescriptorSet *w) {
    size_t extra = A8(n * sizeof(cw_t));
    for (uint32_t k = 0; k < n; k++) { size_t sz; info_of(&w[k], &sz); extra += A8(sz); }
    size_t tot = A8(sizeof(r_cpush)) + extra; r_cpush *r = ring_alloc(tot); uint8_t *at = (uint8_t *)r + A8(sizeof(r_cpush));
    r->id = 2; r->size = (uint32_t)tot; r->idx = idx; r->n = n; r->set = n ? w[0].dstSet : VK_NULL_HANDLE;
    cw_t *c = (cw_t *)at; at += A8(n * sizeof(cw_t));
    for (uint32_t k = 0; k < n; k++) { c[k] = (cw_t){w[k].dstBinding, w[k].dstArrayElement, w[k].descriptorCount, (uint32_t)w[k].descriptorType}; size_t sz; const void *src = info_of(&w[k], &sz); cpy(&at, src, sz); }
    ring_commit(tot);
}
static size_t cmp_consume(const uint8_t *h) {
    const r_cpush *r = (const r_cpush *)h; const uint8_t *at = h + A8(sizeof(r_cpush)); const cw_t *c = (const cw_t *)at; at += A8(r->n * sizeof(cw_t));
    VkWriteDescriptorSet w[MAXW];
    for (uint32_t k = 0; k < r->n; k++) {
        VkDescriptorType t = (VkDescriptorType)c[k].type;
        size_t sz = is_img(t) ? c[k].count * sizeof(VkDescriptorImageInfo) : is_texel(t) ? c[k].count * sizeof(VkBufferView) : c[k].count * sizeof(VkDescriptorBufferInfo);
        w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, r->set, c[k].binding, c[k].elem, c[k].count, t,
                                      is_img(t) ? (const void *)at : NULL, !is_img(t) && !is_texel(t) ? (const void *)at : NULL, is_texel(t) ? (const void *)at : NULL};
        at += A8(sz);
    }
    driver(r->idx, r->n, w);
    return r->size;
}

static int g_mode; static uint64_t g_ccpu, g_pcpu;
static uint64_t tcpu(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static uint64_t mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void pin(int cpu) { cpu_set_t s; CPU_ZERO(&s); CPU_SET(cpu, &s); pthread_setaffinity_np(pthread_self(), sizeof s, &s); }
static int g_cpu_p, g_cpu_c;
static void *consumer(void *a) {
    (void)a; pin(g_cpu_c); uint64_t c0 = tcpu(); long got = 0;
    while (got < NPUSH) {
        uint64_t t = atomic_load_explicit(&g_tail, memory_order_relaxed), h = atomic_load_explicit(&g_head, memory_order_acquire);
        if (t == h) { sched_yield(); continue; }
        uint64_t off = t % RING;
        if (*(uint32_t *)(g_ring + off) == 0xFFFFFFFFu) { atomic_store_explicit(&g_tail, t + (RING - off), memory_order_release); continue; }
        size_t n = g_mode == 1 ? gen_consume(g_ring + off) : cmp_consume(g_ring + off);
        atomic_store_explicit(&g_tail, t + n, memory_order_release); got++;
    }
    g_ccpu = tcpu() - c0; return NULL;
}
static double run(int mode, int check, double *bytes, double *pns, double *cns, double *wall) {
    g_mode = mode; g_check = check; g_bad = 0; atomic_store(&g_head, 0); atomic_store(&g_tail, 0);
    pthread_t th; pthread_create(&th, NULL, consumer, NULL);
    pin(g_cpu_p); uint64_t w0 = mono(), p0 = tcpu(), b0 = 0;
    for (uint32_t i = 0; i < NPUSH; i++) { uint64_t h0 = atomic_load(&g_head); if (mode == 1) gen_produce(i, g_in[i].n, g_in[i].w); else cmp_produce(i, g_in[i].n, g_in[i].w); b0 += atomic_load(&g_head) - h0; }
    g_pcpu = tcpu() - p0; pthread_join(th, NULL); *wall = (mono() - w0) / 1e6;
    *bytes = (double)b0 / NPUSH; *pns = (double)g_pcpu / NPUSH; *cns = (double)g_ccpu / NPUSH; return (double)g_bad;
}
int main(int argc, char **argv) {
    g_ring = aligned_alloc(64, RING); g_in = calloc(NPUSH, sizeof *g_in);
    uint64_t rng = 0x9E3779B97F4A7C15ull; uint64_t nw = 0;
    for (uint32_t i = 0; i < NPUSH; i++) {   // RDR-like after PUSH_DELTA: 1-6 writes; 55 % combined image samplers, 30 % uniform buffers, 10 % storage buffers, 5 % texel buffers
        push_t *p = &g_in[i]; rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; p->n = 1 + (uint32_t)(rng % 6); nw += p->n;
        for (uint32_t k = 0; k < p->n; k++) {
            rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; uint32_t r = (uint32_t)(rng % 100);
            VkDescriptorType t = r < 55 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : r < 85 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : r < 95 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER;
            p->ii[k] = (VkDescriptorImageInfo){(VkSampler)(uintptr_t)(rng | 1), (VkImageView)(uintptr_t)(rng >> 3 | 1), VK_IMAGE_LAYOUT_GENERAL};
            p->bi[k] = (VkDescriptorBufferInfo){(VkBuffer)(uintptr_t)(rng >> 5 | 1), (rng >> 11) & 0xFFFF00, 256 + (rng >> 40 & 0xFF00)};
            p->tv[k] = (VkBufferView)(uintptr_t)(rng >> 7 | 1);
            p->w[k] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, VK_NULL_HANDLE, (uint32_t)(r % 24), 0, 1, t,
                                             is_img(t) ? &p->ii[k] : NULL, !is_img(t) && !is_texel(t) ? &p->bi[k] : NULL, is_texel(t) ? &p->tv[k] : NULL};
        }
    }
    cpu_set_t all; CPU_ZERO(&all); sched_getaffinity(0, sizeof all, &all); int cs[64], n = 0; for (int c = 0; c < 64; c++) if (CPU_ISSET(c, &all)) cs[n++] = c;
    g_cpu_p = cs[0]; g_cpu_c = n > 2 ? cs[n / 2] : cs[n - 1];
    double b, p, c, w; int fails = 0;
    if (run(1, 1, &b, &p, &c, &w) != 0) { printf("FAIL generic: emitted writes differ\n"); fails++; }
    if (run(2, 1, &b, &p, &c, &w) != 0) { printf("FAIL compact: emitted writes differ\n"); fails++; }
    printf("exact check: both encodings emit every write identical to the input (%u pushes, %.2f writes a push)\n", NPUSH, (double)nw / NPUSH);
    int reps = argc > 1 ? atoi(argv[1]) : 7; double gp[16], gc[16], cp[16], cc[16], gb = 0, cb = 0, gw[16], cw[16];
    for (int r = 0; r < reps && r < 16; r++) { run(1, 0, &gb, &gp[r], &gc[r], &gw[r]); run(2, 0, &cb, &cp[r], &cc[r], &cw[r]); }
    // medians
    #define MED(a) ({ double t_[16]; memcpy(t_, a, sizeof(double) * reps); for (int i_ = 0; i_ < reps; i_++) for (int j_ = i_ + 1; j_ < reps; j_++) if (t_[j_] < t_[i_]) { double x_ = t_[i_]; t_[i_] = t_[j_]; t_[j_] = x_; } t_[reps / 2]; })
    double gs[16], csum[16]; for (int r = 0; r < reps; r++) { gs[r] = gp[r] + gc[r]; csum[r] = cp[r] + cc[r]; }
    printf("GENERIC: %.1f bytes a push; producer %.1f ns, consumer %.1f ns, sum %.1f ns a push; wall %.1f ms\n", gb, MED(gp), MED(gc), MED(gs), MED(gw));
    printf("COMPACT: %.1f bytes a push; producer %.1f ns, consumer %.1f ns, sum %.1f ns a push; wall %.1f ms\n", cb, MED(cp), MED(cc), MED(csum), MED(cw));
    printf("compact vs generic: bytes %+.1f %%, producer %+.1f %%, consumer %+.1f %%, sum %+.1f %% (medians of %d interleaved runs; producer cpu%d, consumer cpu%d)\n",
           100 * (cb - gb) / gb, 100 * (MED(cp) - MED(gp)) / MED(gp), 100 * (MED(cc) - MED(gc)) / MED(gc), 100 * (MED(csum) - MED(gs)) / MED(gs), reps, g_cpu_p, g_cpu_c);
    return fails;
}
