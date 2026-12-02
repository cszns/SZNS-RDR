// SEASONS RDR [engine] (SZNSxAtlas L, corrected after the independent review): DM_RDR_HAZARD_SUB's production helpers (dm/gfx/vk_android/vka_hazsub.h), the same
// functions vka_tex.c (view_of, vka_tex_id_in_pass_disjoint) and vka_draw.c (bar_hazard) call:
//   - the reviewer's reproduction: sampling mips 0-2 (of layer 1) while rendering mip 1 (of layer 0) must NOT be eligible (with the pass open view_of would cut the view
//     to mip 0; Control, whose pass ended, reads all three);
//   - exhaustively, an eligible view is never changed by view_of's feedback cut (hz_fb_view_levels), whatever the sampler's pin;
//   - view_of's level range through hz_ref_levels equals the original inline calculation for every input (the refactor changed nothing), and sparse / soft / level-child
//     remapping is reported (ineligible);
//   - aliasing images (zero-shared, pool-reused, level families, resolution shadows, sparse) and non-colour / 3D / multisampled images are not ordinary;
//   - pending pass-end work or a memory write keeps the old end.
#include <stdio.h>
#include "../../gfx/vk_android/vka_hazsub.h"
static int fails;
#define CHECK(c, what) do { if (!(c)) { fails++; printf("FAIL %s\n", what); } } while (0)

// view_of's level calculation as it was before the refactor (vka_tex.c at fd837c37), kept here to prove hz_ref_levels identical
static void old_levels(int has_v, int set_levels, uint32_t base_level, uint32_t nlevels, uint32_t ibase, uint32_t ilevels, uint32_t lvk, int vtrack, uint32_t vmin,
                       int storage, uint32_t *ol0, uint32_t *onl) {
    uint32_t tl = ibase + ilevels - lvk, l0 = has_v && set_levels ? base_level : 0, nl = has_v && set_levels && nlevels ? nlevels : tl > l0 ? tl - l0 : 1;
    if (vtrack && !storage && l0 < vmin) { uint32_t cut = vmin - l0; nl = nl > cut ? nl - cut : 1; l0 = vmin; }
    vksoft_view(ibase, &l0, &nl);
    l0 += lvk;
    *ol0 = l0; *onl = nl;
}

int main(void) {
    // ranges
    CHECK(hz_ranges_meet(0, 1, 0, 1) && !hz_ranges_meet(0, 1, 1, 1) && !hz_ranges_meet(0, 0, 0, 5) && hz_ranges_meet(0xFFFFFFF0u, 0x20, 0xFFFFFFFFu, 1), "range meets");

    // 1. the reviewer's reproduction: view levels 0..2 of a 4-level colour image, the pass renders level 1 (other layer: layers are not used)
    { uint32_t l0, nl; int rm = 1; hz_ref_levels(1, 1, 0, 3, 0, 4, 0, 0, 0, 0, &l0, &nl, &rm);
      uint32_t att = 1; CHECK(!rm && l0 == 0 && nl == 3, "repro: effective levels 0..2, not remapped");
      CHECK(!hz_mips_disjoint(l0, nl, &att, 1), "repro: mips 0-2 against attached mip 1 is NOT eligible");
      uint32_t c0 = l0, cn = nl; CHECK(hz_fb_view_levels(&c0, &cn, att, -1) == 2 && c0 == 0 && cn == 1, "repro: why: view_of would cut the view to mip 0 with the pass open"); }
    // the mip-chain case that stays eligible: sampling level 0 while rendering level 1
    { uint32_t att = 1; CHECK(hz_mips_disjoint(0, 1, &att, 1), "level 0 against attached level 1: eligible"); }
    { uint32_t att[2] = {3, 1}; CHECK(!hz_mips_disjoint(0, 2, att, 2), "two attachments of the image: any attached level inside the view: not eligible"); }

    // 2. exhaustive: an eligible view is never cut, for any pin, single and double attachments
    int bad = 0, eligible = 0;
    for (uint32_t l0 = 0; l0 < 7; l0++) for (uint32_t nl = 1; nl <= 7; nl++) for (uint32_t a = 0; a < 9; a++) for (uint32_t b = 0; b < 9; b++) {
        uint32_t att[2] = {a, b};
        for (int n = 1; n <= 2; n++) if (hz_mips_disjoint(l0, nl, att, n)) {
            eligible++;
            for (int k = 0; k < n; k++) for (int pin = -1; pin < 8; pin++) { uint32_t c0 = l0, cn = nl; if (hz_fb_view_levels(&c0, &cn, att[k], pin) != 0 || c0 != l0 || cn != nl) bad++; }
        }
    }
    CHECK(eligible > 0 && bad == 0, "exhaustive: no eligible view is changed by view_of's feedback cut");

    // 3. hz_ref_levels == the original inline calculation, over every small input; remapping reported
    int diff = 0;
    for (int hv = 0; hv < 2; hv++) for (int sl = 0; sl < 2; sl++) for (uint32_t bl = 0; bl < 5; bl++) for (uint32_t nv = 0; nv < 5; nv++) for (uint32_t ib = 0; ib < 3; ib++)
    for (uint32_t il = 1; il < 6; il++) for (uint32_t lvk = 0; lvk < 3; lvk++) for (int vt = 0; vt < 2; vt++) for (uint32_t vm = 0; vm < 4; vm++) for (int st = 0; st < 2; st++) {
        uint32_t a0, an, b0, bn; int rm; old_levels(hv, sl, bl, nv, ib, il, lvk, vt, vm, st, &a0, &an); hz_ref_levels(hv, sl, bl, nv, ib, il, lvk, vt, vm, st, &b0, &bn, &rm);
        if (a0 != b0 || an != bn) diff++;
    }
    CHECK(diff == 0, "view_of's levels through hz_ref_levels are identical to the original calculation");
    { uint32_t l0, nl; int rm;
      hz_ref_levels(0, 0, 0, 0, 0, 5, 0, 1, 2, 0, &l0, &nl, &rm); CHECK(rm && l0 == 2, "sparse: cut to the wholly mapped levels is reported as remapped");
      hz_ref_levels(0, 0, 0, 0, 0, 5, 0, 1, 2, 1, &l0, &nl, &rm); CHECK(!rm, "sparse cut does not apply to a storage view (as view_of)");
      hz_ref_levels(0, 0, 0, 0, 1, 4, 0, 0, 0, 0, &l0, &nl, &rm); CHECK(rm, "soft texture (base 1): remapped");
      hz_ref_levels(1, 1, 0, 2, 0, 6, 2, 0, 0, 0, &l0, &nl, &rm); CHECK(rm && l0 == 2, "level child (lvk 2): remapped"); }

    // 4. ordinary images only: plain colour yes; every aliasing / remapping / special kind no
    CHECK(hz_ordinary(1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0), "plain colour image: ordinary");
    const char *what[] = {"depth/stencil kind", "3D", "multisampled", "sparse pool (vpool)", "sparse tracked (vtrack)", "soft base", "soft", "level child (par)", "lvk",
                          "parent with children", "resolution shadow", "zero-shared memory", "pool-reused memory", "not colour"};
    for (int c = 0; c < 14; c++) {
        int color = c != 13, kind = c == 0 ? 3 : 0, img3d = c == 1, vpool = c == 3, vtrack = c == 4, soft = c == 6, par = c == 7, rs = c == 10, mz = c == 11, mpool = c == 12;
        uint32_t samples = c == 2 ? 4 : 1, base = c == 5 ? 1 : 0, lvk = c == 8 ? 1 : 0, nkids = c == 9 ? 2 : 0;
        if (hz_ordinary(color, kind, img3d, samples, vpool, vtrack, base, soft, par, lvk, nkids, rs, mz, mpool)) { fails++; printf("FAIL %s counted ordinary\n", what[c]); }
    }

    // 5. pending pass-end work / memory writes keep the old end
    CHECK(hz_no_pending_work(0, 0, 0, 0, 0), "nothing pending: may stay open");
    CHECK(!hz_no_pending_work(1, 0, 0, 0, 0) && !hz_no_pending_work(0, 1, 0, 0, 0) && !hz_no_pending_work(0, 0, 1, 0, 0) && !hz_no_pending_work(0, 0, 0, 1, 0) && !hz_no_pending_work(0, 0, 0, 0, 1),
          "a memory write, deferred uniform updates, BC shadows, transform feedback or the NaN scan: ends as before");

    printf(fails ? "t_android_hazsub: %d failures\n" : "t_android_hazsub: all checks passed (%d eligible combinations checked against the cut)\n", fails ? fails : eligible);
    return fails != 0;
}
