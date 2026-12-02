// SEASONS RDR [engine] (SZNSxAtlas L, corrected after the independent review): the pure decisions of DM_RDR_HAZARD_SUB (vka_draw.c bar_hazard, vka_tex.c
// vka_tex_id_in_pass_disjoint), shared with the production code that must agree with them (view_of's level range and feedback cut), so tests exercise the real functions.
// A draw that samples an image the open pass draws into ends the pass when a game barrier is pending. It may keep the pass open only when that changes nothing it reads:
// an ordinary image (hz_ordinary), no pending pass-end work and no memory write in the pass (hz_no_pending_work), and a sampled view whose effective level range
// (hz_ref_levels, as view_of computes it, unremapped) holds no attached level of that image (hz_mips_disjoint): then view_of's feedback cut (hz_fb_view_levels) leaves
// the view as it is, exactly as when the pass had ended. Layers are not used. Host test: dm/host/tests/t_android_hazsub.c
#ifndef VKA_HAZSUB_H
#define VKA_HAZSUB_H
#include <stdint.h>
#include "vka_soft.h"   // vksoft_view (pure)

// [a0, a0 + an) and [b0, b0 + bn) share an element (an empty range shares none)
static inline int hz_ranges_meet(uint32_t a0, uint32_t an, uint32_t b0, uint32_t bn) {
    if (!an || !bn) return 0;
    uint64_t ae = (uint64_t)a0 + an, be = (uint64_t)b0 + bn;
    return a0 < be && b0 < ae;
}
// SEASONS RDR (SZNSxAtlas L, review correction): the effective, unclipped level range of a sampled view, the one calculation view_of (vka_tex.c) makes before its
// feedback cut and that DM_RDR_HAZARD_SUB's eligibility uses, so the two cannot differ: the registered view's levels (or every level of the texture), a sparse
// texture's cut to its wholly mapped levels (vtrack, vmin; not for storage), the soft remap to image levels (vksoft_view, base) and a level child's offset (lvk).
// Results are image levels, not yet clamped to the image (the callers check l0 < levels and clamp nl). *remapped: the sparse cut, the soft remap or the level-child
// offset changed the range (DM_RDR_HAZARD_SUB treats such a view as ineligible)
static inline void hz_ref_levels(int has_v, int set_levels, uint32_t base_level, uint32_t nlevels, uint32_t img_base, uint32_t img_levels, uint32_t lvk,
                                 int vtrack, uint32_t vmin, int storage, uint32_t *l0, uint32_t *nl, int *remapped) {
    uint32_t tl = img_base + img_levels - lvk;
    *l0 = has_v && set_levels ? base_level : 0;
    *nl = has_v && set_levels && nlevels ? nlevels : tl > *l0 ? tl - *l0 : 1;
    uint32_t o0 = *l0, on = *nl;
    if (vtrack && !storage && *l0 < vmin) { uint32_t cut = vmin - *l0; *nl = *nl > cut ? *nl - cut : 1; *l0 = vmin; }
    vksoft_view(img_base, l0, nl);
    *l0 += lvk;
    if (remapped) *remapped = *l0 != o0 || *nl != on;
}
// The review's rule for keeping a pass open (vka_tex_id_in_pass_disjoint): the sampled view's effective level range [l0, l0 + nl), clamped to the image, holds no
// attached level of that image (att_lv[0..n)). Then view_of's feedback cut (fb_view_levels: only for a view holding the attached level) leaves the view as it is and no
// feedback loop is announced, so the view is the same whether the pass is open or not. Layers are not used (mip-disjoint only)
static inline int hz_mips_disjoint(uint32_t l0, uint32_t nl, const uint32_t *att_lv, int n) {
    if (!nl || !n) return 0;
    for (int i = 0; i < n; i++) if (hz_ranges_meet(l0, nl, att_lv[i], 1)) return 0;
    return 1;
}
// view_of's feedback cut (moved here from vka_tex.c fb_view_levels, unchanged): the levels *l0, *nl (image levels) of a sampled view of a pass's own target, against
// its attached level att. pin: the draw's sampler's pinned level, or -1. A pinned level other than att: that level alone. Otherwise a view starting below att: the levels
// below it. A view leaving att out, a single-level view and a view starting at att itself are left as they are (0); 1 = pinned, 2 = cut below
static inline int hz_fb_view_levels(uint32_t *l0, uint32_t *nl, uint32_t att, int pin) {
    if (att < *l0 || att - *l0 >= *nl || *nl < 2) return 0;
    if (pin >= 0) { uint32_t lv = *l0 + ((uint32_t)pin < *nl ? (uint32_t)pin : *nl - 1); if (lv != att) { *l0 = lv; *nl = 1; return 1; } }
    if (att > *l0) { *nl = att - *l0; return 2; }
    return 0;
}
// An ordinary image for DM_RDR_HAZARD_SUB: colour (kind < 3), not 3D, single-sampled, and none of what can alias or remap its storage or levels: sparse residency
// (vpool, vtrack), a soft texture's left-out level (base, soft), a level family (par, lvk, nkids), a resolution-scaled shadow (rs), zero-shared memory (mz) or memory
// a later image may reuse (mpool). Any of these: the pass ends as before
static inline int hz_ordinary(int color, int kind, int img3d, uint32_t samples, int vpool, int vtrack, uint32_t base, int soft, int par, uint32_t lvk, uint32_t nkids,
                              int rs, int mz, int mpool) {
    return color && kind < 3 && !img3d && samples <= 1 && !vpool && !vtrack && !base && !soft && !par && !lvk && !nkids && !rs && !mz && !mpool;
}
// No pass-end work pending and no memory written in the pass: deferred inline uniform updates (ub_n), block-compressed shadow targets (nbc), transform feedback (tf),
// the NaN scan (nan) all happen at a pass end, and a memory write (swrite) needs the end's barrier. Any of these: the pass ends as before
static inline int hz_no_pending_work(int swrite, int ub_n, int nbc, int tf, int nan) { return !swrite && !ub_n && !nbc && !tf && !nan; }
#endif
