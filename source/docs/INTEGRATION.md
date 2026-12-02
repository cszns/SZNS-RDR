# Seasons RDR Native: integration notes

What this fork changes on top of Peanuts Native, how it is classified, and how to carry it forward. Written on branch `exp-integration` (from `exp-blitz3`, 2026-11-27). No code changed with it. The standing rules are in [CLAUDE.md](../CLAUDE.md).

## (a) Baselines and upstream commits

| What | Commit | Note |
|---|---|---|
| Upstream Peanuts Native merge base | `0766fc9c` | `origin/main` of igawa6/peanuts-native, 2026-11-25 ("Update the game catalog…"). The last upstream commit this fork contains. |
| Seasons layer on upstream | `c0329c9c` … `af8bf8eb` (5 commits) | Seasons Peanuts Native: own identity and signing, Obsidian UI, DSU motion, Joy-Con. 67 files, mostly `android/app`. Not part of the RDR work. |
| **Baseline for the RDR work** | `856525fc` (tag `seasons-rdr-v0.6`) | "Seasons RDR V0.6: early shader capture and expanded shader profile". Everything below is measured from here. |
| Experimental G | `a2a3e555` (tag `baseline-G`) | RDR profile, RPF6 shader extraction, encoder and dedup switches, telemetry. |

Upstream commits cherry-picked onto this fork (all with `git cherry-pick -n`, so the hash is named in our commit message, not added by git):

| Upstream | Subject | In our commit | Change for this fork |
|---|---|---|---|
| `dbce66e8` | vk_android: scope transfer, clear-outside, and dispatch-settle barriers | `31974a15` | default of `DM_VK_BAR_SCOPED` set to 0 |
| `0c98ba46` | vk_android: scope pass-end barrier and fix TF / failed-walk writes | `31974a15` | (same) |
| `a72e63bf` | t_android_gbar: cover vka_gbar.c COMPUTE->ALL and since=VKGB_NONE cases | `31974a15` | none |
| `22b580ca` | vk_android: DM_VK_BAR_SCOPED=0 brings back the full barriers … | `31974a15` | default 1 → 0 |
| `2b42e579` | vk_android: defer outside-pass OP_UPDATE_UB until next GPU consumer | `bd9a861c` | default of `DM_VK_UB_DEFER_OUTSIDE` set to 0 |
| `151b236d` | vka_exec: document why signal/sync/counter/cond ops need no UB flush | `bd9a861c` | none |

Upstream has 169 more commits since `0766fc9c` (109 touching `dm/gfx/vk_android`, `dm/host`, `dm/gfx/nvn`, `android/`) that are not in this fork. The ones with a likely effect here: `d95f912d` (KGSL GPU floor steps), `4d3809a4` / `df9d4000` (NVN empty-pool command memory), `a26b7b0b` (Android thermal cap), `f447466d` (`place_join_mb`), `bf695607` (dirty-tracker fix), `38797324`, `f72ab3fb`. `5089fa48` removes the Switch 2 profiles (1.5 M lines) and will conflict.

### Our commits since the baseline, classified

| Commit | Subject | Class |
|---|---|---|
| `a2a3e555` | Experimental G baseline | **[rdr]** mostly (profile, RPF6 tools, tuned defaults); its encoder / dedup / telemetry code is engine work bundled in |
| `1ce1f522` | docs: register DM_RDR_* switches | [rdr] |
| `a366cc81` | diag: placement phase timing | [engine] |
| `522c450d` | diag: texture first-use and descriptor phase timing | [engine] |
| `8d91fa48` | DM_RDR_PREWARM_MEM | [engine] |
| `d1cb49f5` | DM_RDR_PREWARM_REFILL | [engine] |
| `91741da0` | DM_RDR_FRAMERATE | [engine] |
| `31974a15` | scoped barriers (upstream) | [engine] |
| `bd9a861c` | outside-pass uniform defer (upstream) | [engine] |
| `fa1d0aa7` | diag: [rdr-gpuparts] | [engine] |
| `eee1fa8a` | DM_RDR_DONTCARE, load/store counters | [engine] |
| `6098ff05` | DM_RDR_SPIN_BACKOFF, thread CPU | [engine] |
| `2d41d09f` | DM_RDR_AFFINITY | [engine] |
| `7d44e54b` | DM_RDR_TEX_BUDGET | [engine] |
| `64cf61a2` | DM_RDR_IMG_POOL | [engine] |
| `63db2653` | DM_RDR_TELEMETRY_FULL, cost line | [engine] |
| `cf3fe925` | [rdr-ubwc], DM_RDR_UBWC_FIX | [engine] |
| `833b6c71` | DM_RDR_TRANSIENT | [engine] |
| `4c5b9aa0` | diag: [rdr-gpucost] | [engine] |
| `f14eefaf` | diag: [rdr-redundant] | [engine] |
| `b8a9c128` | DM_RDR_PASS_MERGE | [engine] |
| `385c9026` | DM_RDR_BIND_DEDUP | [engine] |
| `53de0636` | diag: [rdr-shadow] | [engine] (the report is generic; it was written for RDR's shadow cascades) |
| `eb58cc9f` | [rdr] docs: integration notes, standing rules | [rdr] |
| `a14321e0` | [engine] DM_RDR_PROF profiler, `[rdr-replay]` counters | [engine] |
| `fec5e036` | [engine] DM_RDR_ENV_CACHE | [engine] |
| `c2d0a3cd` | [engine] tools: rdr_prof_symbolize.py | [engine] |
| `3dd0aa3c` | [rdr] docs: Blitz4 | [rdr] |
| `8b51104e` | [engine] [rdr-binds], DM_RDR_VB_DEDUP | [engine] |
| `6cfbecf6` | [engine] [rdr-query], DM_RDR_QUERY_BOOLEAN | [engine] |
| `c3adade0` | [engine] DM_RDR_FENCE_FAST, DM_RDR_LC_LAZY | [engine] (two switches in one commit: they share one telemetry line) |
| `5961ad27` | [engine] [rdr-driver] | [engine] |
| `a13f4dd2` | [rdr] docs: Blitz5 | [rdr] |
| `aa4d9052` | [engine] [rdr-desc], [rdr-eds3], [rdr-multidraw] | [engine] |
| `3c421481` | [engine] DM_RDR_DRV_BENCH | [engine] |
| `52e0091d` | [rdr] docs: Blitz6 | [rdr] |
| `80ef4f4f` | [engine] [rdr-sync], DM_RDR_SYNC_VERIFY | [engine] |
| `e2315a2f` | [engine] DM_RDR_LOCK_SPIN | [engine] |
| `d3b05b34` | [engine] DM_RDR_COND_SIGNAL | [engine] |

None of the [engine] code checks the title: it runs for any game when its switch is set. The `DM_RDR_` / `[rdr-…]` names only say where it was made. Before offering any of it upstream, rename the switches and log tags (for example `DM_VK_PASS_MERGE`, `[vk-gpucost]`).

## (b) Files changed since `856525fc`

| File | Class | Why |
|---|---|---|
| `dm/games/01007820196A6000/game.tsv` | [rdr] | RDR profile: `fps_target 60`, `present_interval display` |
| `dm/games/01007820196A6000/shader_map.tsv` | [rdr] | RDR shader keys (3,586 rows) from the RPF6 extraction |
| `dm/games/01007820196A6000/shader_pairs.tsv` | [rdr] | RDR shader pairs |
| `dm/gfx/tools/rpf6.py` (new) | [rdr] | reads Rockstar RPF6 archives (RDR's RomFS) for shader extraction |
| `dm/gfx/tools/shader_split.py` | [rdr] | `rpf_jobs` / `rpf_shaders`: shaders inside RPF6 archives |
| `android/app/build.gradle` | [engine] | `-PnxRdrHotpathO3` → `NX_RDR_HOTPATH_O3` |
| `android/host/CMakeLists.txt` | [engine] | `NX_RDR_HOTPATH_O3`: -O3 on five hot files (off by default) |
| `android/app/Task` | ? | an empty file committed in `a2a3e555`, most likely by accident; not used |
| `android/app/.../GameActivity.java` | [engine] | passes `DM_RDR_FRAMERATE` to the display-mode request; logs the mode |
| `android/app/.../RunningDisplayMode.java` | [engine] | display mode of a requested rate (`DM_RDR_FRAMERATE`) |
| `dm/gfx/nvn/hle_nvn.c` | [engine] | `[rdr-telemetry]` and sched snapshot (`a2a3e555`), the summary hook, longer `[longframe]` buffers, `OP_DISCARD` recording; `DM_LONGFRAME=0` skips the collection too (`lf_on`); calls `vka_rdr_bench_tick` every 300 frames (`DM_RDR_BENCH_STATS`) |
| `dm/gfx/nvn/nvn_obj.h` | [engine] | `OP_DISCARD` / `p_discard` (`DM_RDR_DONTCARE`) |
| `dm/gfx/nvn/nvn_capture.c` | [engine] | `OP_COUNT_` 59, `OP_DISCARD` as a plain record |
| `dm/host/hle_thread.c` | [engine] | telemetry wait threshold; `DM_RDR_SPIN_BACKOFF`; `dm_rdr_prof_wait_fns` (`DM_RDR_PROF`); `[rdr-sync]`, `G_LOCK`, `DM_RDR_SYNC_VERIFY`, `DM_RDR_LOCK_SPIN`, `DM_RDR_COND_SIGNAL`; guest sleep / native wait timing only with `DM_LONGFRAME` on (`g_lf_diag`); `DM_RDR_SIG_DEFER` (signal after the global lock is let go, `sig_pend` pin; SZNSxAtlas); `DM_RDR_WAITQ` (address-indexed wait buckets, checked against the full scan under `DM_RDR_SYNC_VERIFY`; SZNSxAtlas); `DM_RDR_SYNC_FAST` (ArbitrateLock answered without the global lock when the word already differs; SZNSxAtlas) |
| `dm/host/tests/t_android_gbar.c` | [engine] | upstream test cases (`a72e63bf`, `22b580ca`) |
| `dm/host/tests/t_android_oqb.c`, `Makefile` | [engine] | new (SZNSxAtlas): `vka_oqb.h` against the per-report path on a fake ring, ready-mark order, a replay thread against a completion thread |
| `dm/host/tests/t_android_encwake.c`, `Makefile` | [engine] | new (SZNSxAtlas): the encoder hand-off protocol with wake coalescing, real futexes, ThreadSanitizer |
| `dm/gfx/vk_android/vka_rdr.c` (new) | [engine] | the 300-frame telemetry summary, `DM_RDR_AFFINITY` (with the `noprime` / `mid` topology tokens, SZNSxAtlas), `[rdr-bench]` (`DM_RDR_BENCH_STATS`, SZNSxAtlas), the PGO profile flush (instrumented builds only, SZNSxAtlas), copy / merge / bind wrappers, `[rdr-replay]` and its counting wrappers, `DM_RDR_ENV_CACHE` counter, `DM_RDR_VB_DEDUP` wrappers and `[rdr-binds]`, the hot path line, `[rdr-multidraw]` and the phase 1 lines, the `[rdr-sync]` call |
| `dm/gfx/vk_android/vka_prof.c` (new) | [engine] | `DM_RDR_PROF` sampling profiler (`[rdr-prof]`) |
| `dm/gfx/vk_android/vka_bench.c` (new) | [engine] | `DM_RDR_DRV_BENCH` start-up driver micro-benchmark (`[rdr-bench]`) |
| `dm/gfx/vk_android/vka_worker.c` | [engine] | replay job times for `[rdr-replay]` (`DM_RDR_PROF`) |
| `dm/tools/rdr_prof_symbolize.py` (new), `dm/tools/tests/test_rdr_prof_symbolize.py` (new) | [engine] | names `libnxhost+0x…` offsets of `[rdr-prof]` from the APK's symbol map |
| `dm/gfx/vk_android/vka.h` | [engine] | declarations: phase counters, image fields, pass merge, transient; `vka_getenv_c` (`DM_RDR_ENV_CACHE`); `vka_rdr_ctr_on` (counters only with `DM_RDR_TELEMETRY=1`) |
| `dm/gfx/vk_android/vka_dev.c` | [engine] | prewarm and refill, phase counters, wrapper installs (also `DM_RDR_PROF`'s, `DM_RDR_VB_DEDUP`'s), `DM_RDR_FENCE_FAST`, `[rdr-driver]`, the benchmark's extensions and call (`DM_RDR_DRV_BENCH`); `vka_rdr_ctr` |
| `dm/gfx/vk_android/vka_draw.c` | [engine] | dedups (`a2a3e555`), discard / don't care, transient, pass merge, counters, cached getenv (`DM_RDR_ENV_CACHE`), filter counters and command buffer hook (`[rdr-binds]`), `[rdr-desc]` and `[rdr-eds3]` counters; `[rdr-redundant]` / `[rdr-gpuparts]` counters only with `DM_RDR_TELEMETRY=1` |
| `dm/gfx/vk_android/vka_enc.c` | [engine] | encoder nice / spin / wait stats (`a2a3e555`), spin cap, vkCmd counts by type (`DM_RDR_PROF`); `DM_RDR_ENC_COALESCE` wake coalescing and `vka_enc_wake_stats` (SZNSxAtlas) |
| `dm/gfx/vk_android/vka_exec.c` | [engine] | GPU part times, merge flush points, redundant-work counters, time by record kind (`DM_RDR_PROF` + `TELEMETRY_FULL`), `[rdr-query]`, `DM_RDR_QUERY_BOOLEAN`; part and redundant counters only with `DM_RDR_TELEMETRY=1`; `DM_RDR_OQ_BATCH` (batched occlusion-query completion, `oq_publish` shared by both paths, `[rdr-query] completion` counts, cumulative and also counted for `DM_RDR_BENCH_STATS`: `vka_oq_completion_counts`) |
| `dm/host/hle_oe.c` | [engine] | `oe::RestartProgram` (program restart: launch parameter kept, the launcher ends the run and starts the game again) and `oe::TryPopLaunchParameter` popping that parameter once (SZNSxAtlas H) |
| `dm/host/launch_param.h` | [engine] | new (SZNSxAtlas H): the launch parameter file, written whole or not at all, popped once |
| `dm/host/front.h`, `dm/host/plat/front_android.c`, `dm/host/android/input_android.h` | [engine] | `front_restart_program`, `nxhost_restart_callback` (SZNSxAtlas H) |
| `android/app/src/main/cpp/nxlaunch.c` | [engine] | `restart_setup`: the restart callback into `ProgramRestart.request` (SZNSxAtlas H) |
| `android/app/src/main/java/dev/nxnative/android/ProgramRestart.java` | [engine] | new (SZNSxAtlas H): ends the run, the main process starts the game again once the old process is gone; `GameActivity` (screen, `DM_LAUNCH_PARAM*`, `end()` package-private), `MainActivity.fromIntent` hook |
| `dm/host/hle_fs.c` (H) | [engine] | `DM_RDR_SAVE_TRACE` and a `[RED]` line for a Commit of an unmounted name (SZNSxAtlas H) |
| `dm/host/tests/t_android_restart.c`, `dm/tools/tests/test_program_restart.py` | [engine] | new (SZNSxAtlas H): launch parameter durability and pop-once; the restart's wiring |
| `android/app/src/main/java/dev/nxnative/android/RestartScreen.java` | [engine] | new (SZNSxAtlas H2): the program restart's black transition screen (`DM_RDR_RESTART_SCREEN=1`, default 0); `ProgramRestart` (switch, `fromScreen`, shared wait), `GameActivity` (`endForRestart`, the switch read), `AndroidManifest.xml` (activity), `res/values/seasons_game_theme.xml` (`Theme.Seasons.Restart`), `hle_oe.c` (logs the mode), `test_program_restart.py` (new checks) |
| `android/app/src/main/java/dev/nxnative/android/TouchControls.java`, `GameActivity.java`, `dm/host/plat/front_android.c` (I) | [engine] | `DM_RDR_TOUCH_REDRAW`: the on-screen controls' redraws coalesced (whole-pixel changes, at most once a game frame); the host logs the switch (SZNSxAtlas Phase I) |
| `dm/host/hle_thread.c` (I) | [engine] | `DM_RDR_G_SPIN` (bounded trylocks before G's kernel wait), `DM_RDR_LOCK_SPIN_KIND` (separate lock / condition spin budgets) (SZNSxAtlas Phase I) |
| `dm/host/hle_hid.c`, `dm/host/dm_input.h`, `dm/host/android/input_android.c` (I) | [engine] | `dm_motion_demanded`, `DM_RDR_GYRO_LAZY` (gyroscope only after the game's first six-axis call) (SZNSxAtlas Phase I) |
| `dm/gfx/vk_android/vka_draw.c` (I) | [engine] | `rp_end_hazard` (hazard ends real under `DM_RDR_PASS_MERGE`), `DM_RDR_CLEAR_LAYERS` (layer-range depth clears in the pass) (SZNSxAtlas Phase I) |
| `dm/tools/tests/test_phase_i_efficiency.py` | [engine] | new (SZNSxAtlas Phase I): source checks of the Phase I switches and their off paths |
| `dm/host/hle_thread.c` (K) | [engine] | `DM_RDR_SYNC_ATTR` (attribution keeping the lock policy, `[rdr-syncattr]`), `DM_RDR_PICK_ONCE` (`pick_more`: one waiter walk per handoff / signal), `DM_RDR_WAIT_DIRECT` prototype (`block_direct`, `pub_flush`, `G_RELEASE_AFTER_BLOCK`; test hooks and mutants under `DM_TEST_*`) (SZNSxAtlas Phase K) |
| `dm/gfx/nvn/hle_nvn.c` (K) | [engine] | power_line calls `dm_rdr_sync_attr_report` every 300 frames (SZNSxAtlas Phase K) |
| `dm/host/tests/t_peanuts_syncdet.c`, `dm/host/tests/Makefile` (K) | [engine] | new (SZNSxAtlas Phase K): deterministic lock / condition cases over the switch matrix, negative controls, ASan/TSan builds, `--bench` job convoy |
| `dm/tools/tests/test_phase_k_sync.py` | [engine] | new (SZNSxAtlas Phase K): source checks of the Phase K contract points; `test_phase_i_efficiency.py` follows the new `G_LOCK` |
| `dm/gfx/vk_android/vka_hazsub.h`, `dm/host/tests/t_android_hazsub.c` | [engine] | new (SZNSxAtlas Phase L): `DM_RDR_HAZARD_SUB`'s subresource predicate and its host test |
| `dm/gfx/vk_android/vka_draw.c`, `vka_tex.c`, `vka.h`, `dm/gfx/nvn/hle_nvn.c` (L) | [engine] | `DM_RDR_HAZARD_SUB` (attachment layer ranges `vka_tex_feedback_sub`, `vka_tex_id_in_pass_disjoint`, `bar_hazard`, `[rdr-hazard]` via power_line) (SZNSxAtlas Phase L) |
| `dm/gfx/vk_android/vka_rdr.c`, `dm/host/plat/front_android.c` (L) | [engine] | `DM_RDR_CPUSET` whole-process prime-exclusion experiment (`vka_rdr_cpuset_apply`) (SZNSxAtlas Phase L) |
| `dm/tools/tests/test_phase_l.py` | [engine] | new (SZNSxAtlas Phase L): source checks of `DM_RDR_HAZARD_SUB` and `DM_RDR_CPUSET` |
| `dm/gfx/vk_android/vka_cpuset.h`, `dm/host/tests/t_android_cpuset.c` | [engine] | new (SZNSxAtlas Phase L, review correction): `DM_RDR_CPUSET`'s decisions (physical prime core, own mask less the prime, read back) and their host test on real threads |
| `dm/gfx/vk_android/vka_hazsub.h`, `vka_tex.c` (L, review correction) | [engine] | shared reference-view helper `hz_ref_levels` used by `view_of`; `hz_fb_view_levels` (moved), `hz_ordinary`, `hz_no_pending_work`; mips-only eligibility |
| `dm/host/tests/t_android_encpush.c` | [engine] | new (SZNSxAtlas Phase L): host mock of the encoder's push-descriptor record, generic against compact (measured; not implemented) |
| `dm/gfx/vk_android/vka_rdr.c` PGO tick, `android/host/CMakeLists.txt`, `android/app/build.gradle` (L) | [engine] | representative PGO profiles (reset after each write, `DM_RDR_PGO_SCOPE`), stale-profile diagnostics kept, `-PnxRdrPgoMfs` (SZNSxAtlas Phase L) |
| `dm/gfx/vk_android/vka_oqb.h` | [engine] | new (SZNSxAtlas): the batched occlusion-query completion's window and merged resets, `DM_RDR_OQ_BATCH` |
| `dm/gfx/vk_android/vka_encwake.h` | [engine] | new (SZNSxAtlas): when a sleeping command encoder is woken, `DM_RDR_ENC_COALESCE` |
| `dm/gfx/vk_android/vka_gbar.c`, `vka_gbar.h` | [engine] | upstream scoped barriers |
| `dm/gfx/vk_android/vka_gprof.c` | [engine] | `[rdr-gpucost]` |
| `dm/gfx/vk_android/vka_imgmem.c` | [engine] | bind phases, image block prewarm, `DM_RDR_IMG_POOL` |
| `dm/gfx/vk_android/vka_mem.c` | [engine] | placement phase timing, `DM_RDR_LC_LAZY`; lookup misses counted only with `DM_RDR_TELEMETRY=1` |
| `dm/gfx/vk_android/vka_perf.c` | [engine] | phases on the `[longframe]` line; `dm-lfthreads` not started with `DM_LONGFRAME=0`; `DM_RDR_ADPF_EFF` (replay/encoder hint session reporting real work, power efficiency; SZNSxAtlas) |
| `dm/gfx/vk_android/vka_present.c` | [engine] | `DM_RDR_FRAMERATE` (change strategy ALWAYS) |
| `dm/gfx/vk_android/vka_tex.c` | [engine] | image caps cache (`a2a3e555`), phases, `DM_RDR_UBWC_FIX`, `DM_RDR_TEX_BUDGET`, transient reads, discard |
| `dm/gfx/vk_android/vka_ctl.c`, `vka_dlss.c`, `vka_tf.c` | [engine] | upstream barrier totals; transient reads; merge guard |
| `docs/env_switches.tsv`, `docs/advanced_settings.tsv` | [rdr] | switch registry rows |
| `docs/reference/rendering.md` | [engine] | upstream UB-defer default note |
| `android/app/src/main/java/dev/nxnative/android/RdrCpuScheduling.java` (new, Phase O `e24897ed`, `d01720e3`) | [rdr] | CPU scheduling (Automatic, Unrestricted, Thermal Efficiency; each with a one-line explanation) in Settings > Speed and on RDR's game page > Speed, one preference (`744191fb`): stored in `szns_rdr_performance`, turned into `DM_RDR_CPUSET=launch-noprime` or `0` at launch for RDR; replaces Use fast cores in the standalone app; forces `DM_RDR_GYRO_LAZY=0`; documented in `wiki/Settings-Performance.md` |
| `android/app/src/main/java/dev/nxnative/android/RdrPolicy.java` (new, O23 `8ad5084f`) | [rdr] | the launch policy split by dependency: portable baseline (37), device (10), firmware (4), threaded-encoder tuning (5) and inline encoding (1); Thermal Efficiency and inline encoding on their own firmware lists; the `[rdr-policy]` line. `RdrCandidate.java` now only supplies the device's values; `RdrPolicyJvmTest.java` (new) and `dm/tools/tests/test_phase_o23_policy.py` (new) test it |
| `dm/gfx/vk_android/vka_cpuset.h`, `vka_rdr.c` (O23 `1d82af11`) | [engine] | `cs_pick_prime_safe`: one comparable metric over every present CPU, two stable reads, a unique maximum, else Android-managed with the reason; Android-excluded prime core; `cs_apply_outcome` (complete / partial / none); `DM_RDR_LAUNCH_REPORT` once-per-launch lines. Changes `vka_rdr_cpuset_apply` and `vka_rdr_affinity_tick`: both need the reviewed PGO exceptions in the integration package |
| `dm/tools/tests/test_phase_o_identity.py` (new, Phase O correction) | [rdr] | the standalone app is recognised by `BuildConfig.NX_SZNS_RDR`, never a package literal in Java |
| `android/app/src/main/java/dev/nxnative/android/RdrCandidate.java` (new, Phase O `d01720e3`) | [rdr] | the private ENC0 candidate's defaults (the benchmark-M release config + `DM_VK_ENC=0`) for RDR on the firmware whose fingerprint SHA-256 the build names (`-PnxRdrCandidateFingerprintSha256`); user env lines come after them |
| `dm/gfx/vk_android/vka_rdr.c` `DM_RDR_CPUSET=launch-noprime` (Phase O `e24897ed`) | [engine] | one pass at `front_run` (before the guest threads start; they inherit the mask), not re-applied every 300 frames; changes libnxhost.so, so the Phase M profile must be checked against it |
| `android/app/build.gradle`, `AndroidManifest.xml`, `res/values/seasons_game_theme.xml` (Phase O `d9438325`, `16decdad`, `d01720e3`) | [rdr] | label SZNS RDR for `-PnxAppId=seasonsrdr`, `Theme.SznsRdr.Game` / `.Restart` (matching black windows), `nxRdrCandidateFingerprintSha256` |
| Launcher UI: `MainActivity`, `GameActivity`, `GameSettings`, `TouchControls`, `dev/peanuts/overlay/Hud*.java`, `dev/peanuts/ui/{AboutPage,SeasonsBrand,SeasonsHistory,SettingsSections}.java` (Phase O `f3178630`, corrected in `bc6f0f18`) | [rdr] | SZNS identity (home: the Peanuts Native wordmark with the small SZNS mark above it, `054d35c2`), the SZNS pill preset on a fresh install only (any saved overlay choice, `pn_overlay_*` included, keeps the upgrade's own), controller skin default |

## (c) Environment switches and compile flags

Test results from the A/B runs in `<test folder>` (`rdr-ab.sh`, about 2.5–6 minutes each, Adreno 750 tablet, Turnip v27). Runs of the same settings differ widely (`blitzbase` 7 hitches, `blitzbase2` 51), so one run is rarely conclusive: **good** / **bad** below means a clear change in more than noise; otherwise neutral or untested.

The final run-by-run results and verdicts are in (i), the final configuration in (j), drivers in (k).

**This fork's switches** (all default off unless said):

| Switch | Default | Meaning | Result |
|---|---|---|---|
| `DM_RDR_PREWARM_MEM` | 0 | prewarm n staging blocks and 2 image blocks off the replay thread | **good** at 8 (allocation hitches gone in the long runs: `prewarm8` 0.2 hitches/min after 90 s vs 0.4); kept at 8 |
| `DM_RDR_PREWARM_REFILL` | 0 | refill the prewarmed staging blocks in the background | neutral to bad (one run, 10 hitches/min after 90 s) |
| `DM_RDR_TELEMETRY` | 0 | 300-frame summaries, cheap diagnostics | used in every run |
| `DM_RDR_TELEMETRY_FULL` | 0 | per-call phase timing, `[rdr-gpucost]` | neutral (one run) |
| `DM_RDR_FRAMERATE` | 0 | window and display mode pinned to a rate | untested |
| `DM_RDR_DONTCARE` | 0 | skip loading targets the game discarded | untested |
| `DM_RDR_SPIN_BACKOFF` | 0 | guest waits sleep after 50 µs | neutral (process CPU 236 % vs ~250 %, no heat change) |
| `DM_RDR_AFFINITY` | unset | pin host threads by name | untested |
| `DM_RDR_TEX_BUDGET` | 0 | spread pool-read image makes over frames | bad or noise (one run, 31 hitches/min) |
| `DM_RDR_IMG_POOL` | 0 | reuse large image memory | inconclusive (75 vs 10 hitches in two runs) |
| `DM_RDR_UBWC_FIX` | 0 | no storage use on render targets until needed | untested |
| `DM_RDR_TRANSIENT` | 0 | no store for never-read targets | untested |
| `DM_RDR_PASS_MERGE`, `_VERIFY` | 0 | continue passes begun again on the same targets | untested |
| `DM_RDR_BIND_DEDUP` | 0 | skip repeated pipeline binds | untested |
| `DM_RDR_PROF` | 0 | in-process sampling profiler (`[rdr-prof]`, `[rdr-replay]`); `=<hz>` sets the rate | untested (diagnostic) |
| `DM_RDR_ENV_CACHE` | 0 | per-thread cache of four hot-path getenv strings | untested |
| `DM_RDR_VB_DEDUP` | 0 | skip vertex / index buffer and vertex input calls that repeat the bound state | untested |
| `DM_RDR_QUERY_BOOLEAN` | 0 | non-precise occlusion queries only where proven safe (RDR: stays precise) | untested; no effect on RDR by design |
| `DM_RDR_FENCE_FAST` | 0 | lock-free last-fence read at each memoized texture view | untested |
| `DM_RDR_LC_LAZY` | 0 | address lookup cache not cleared at each segment generation | untested |
| `DM_RDR_DRV_BENCH` (`_N`, `_MS`) | 0 | start-up driver micro-benchmark (`[rdr-bench]`) | untested (diagnostic) |
| `DM_RDR_LOCK_SPIN` | 0 | adaptive 2-40 us spin before a guest lock or condition sleep | untested on device; sync stress test passes |
| `DM_RDR_COND_SIGNAL` | 0 | futex wake only for threads asleep in their wait | untested on device; sync stress test passes |
| `DM_RDR_SYNC_VERIFY` | 0 | wait list and lock word checks after each lock op | debug |
| `DM_RDR_ENC_NICE` | -8 | encoder thread nice value | baseline value |
| `DM_RDR_ENC_CONSUMER_SPIN` | `DM_VK_ENC_SPIN` | encoder consumer spin (µs) | baseline sets 0 |
| `DM_RDR_ENC_PROFILE` | **on** | encoder per-kind timing | baseline sets 0 |
| `DM_RDR_ENC_WAIT_STATS` | 0 | encoder wait line | baseline 0 |
| `DM_RDR_IMAGE_CAP_CACHE` | **on** | cache of image format capabilities | baseline 1 |
| `DM_RDR_COMBINED_IMEM_QUERY` | **on** | one memory-requirements query | baseline sets 0 |
| `DM_RDR_VBUF_DEDUP` | 0 | skip repeated vertex buffer binds | baseline sets 1 |
| `DM_RDR_SSBO_DEDUP`, `_TEX_`, `_SAMP_`, `_IMG_`, `_PUSH_DEDUP` | 0 | skip repeated binds of each kind | baseline 0 |
| `DM_RDR_VBUF_DIAG`, `DM_RDR_SCHED_DIAG` | 0 | diagnostics | baseline 0 |

Three of these default **on** (`ENC_PROFILE`, `IMAGE_CAP_CACHE`, `COMBINED_IMEM_QUERY`, from `a2a3e555`). That breaks rule 3 of [CLAUDE.md](../CLAUDE.md); flipping them is a behaviour change left for a later job.

**Engine switches the RDR baseline env sets** (`env.txt` on the tablet, defaults from `docs/env_switches.tsv`):

| Switch | Default | Baseline | Result |
|---|---|---|---|
| `DM_VK_PUSH_DELTA` | off | 1 | baseline |
| `DM_VK_GPU_FLOOR` / `_AUTO` / `_PERIOD` | 100 / 0 / game | 0 / 2 / 16.67 | baseline (AUTO=2 has no effect with FLOOR=0); FLOOR=100 run has no summary |
| `DM_VK_INSTANCE` | off | 1 | baseline (instanced draws for repeated meshes) |
| `DM_VK_CHUNK`, `DM_VK_CHUNK_PASS` | 150, 150 | 600, 600 | baseline (pre-2026-11-21 defaults) |
| `DM_VK_ADPF` | on | 0 | `adpf1` run: neutral to bad (CPU 265 %, no heat change) |
| `DM_VK_ENC_SPIN`, `DM_VK_ENC_BATCH` | 200, 4096 | 50, 8192 | baseline |
| `DM_VK_REPLAY_NICE` | -8 | -8 | baseline |
| `DM_QOS_MAP`, `DM_QOS_EDGES` | 0, 44,59 | 0, 44,59 | baseline |
| `DM_YIELD_BACKOFF`, `DM_SPIN_POLL`, `DM_SPIN` | 250:2000, 2000, 1 | same | baseline |
| `DM_WATCH_STALL` | 15 (with `DM_WATCH`) | 30 | baseline (stall watchdog) |
| `DM_VK_WORKER_FRAMES` | 1 | 1 | `worker2` (=2): neutral, more allocation hitches |
| `DM_VK_BAR_SCOPED` | 0 here | 0 | `barscoped`: neutral (hitch count within noise, no heat change) |
| `DM_VK_UB_DEFER_OUTSIDE` | 0 here | 0 | `ubdefer`, `gpupair`: neutral |

**Compile and build flags (SZNSxAtlas, G6):** `-PnxRdrPgo=gen` builds a PGO-instrumented `libnxhost.so` (profile flushed every `DM_RDR_PGO_FLUSH_S` s to `DM_RDR_PGO_DIR` or `DM_TEMP`; never for thermal tests), `-PnxRdrPgo=<abs .profdata>` an optimised one, `-PnxRdrThinLto=true` ThinLTO on the host library, `-PnxRdrDebuggable=false` a bring-up build that is not debuggable (same key) (`android/host/CMakeLists.txt` `nx_rdr_compiler_experiments`, `android/app/build.gradle`). **Compile and build flags:** `-PnxRdrHotpathO3=true` → `-DNX_RDR_HOTPATH_O3=ON`: -O3 on `hle_thread.c`, `hle_nvn.c`, `vka_draw.c`, `vka_enc.c`, `vka_exec.c` (off; builds; +12 KB `libnxhost.so`; untested on device). Re-checked for SZNSxAtlas Build D at `fc26ef90`: the compile database gives those five files `-O2 -O2 -O3` (the target's `-O2`, then the property, which replaces `VKA_C`'s `-O2`), every other file `-O2`, no fast-math / LTO / arch flags; `libnxhost.so` 7614968 bytes against 7580552 at O2 (+34 KB). Build parameters used: `-PnxApp=peanuts -PnxAppId=seasonsrdr -PnxLabel="Seasons RDR Native" -PnxGames=01007820196A6000 -PnxPackEngine=fake`.

## (d) RDR shaders and game pack

- **Profile:** [dm/games/01007820196A6000](../dm/games/01007820196A6000/game.tsv): `build v262144` with module build IDs `main=37531419da7654ec3f5b586693f7f331` and `sdk=8618895246b420329b77746b960a66ab`, `modules main sdk`, `romfs_marker audio_switch.rpf`, `zip_store .bk2:.pkdswitch:.rpf:.metallib`, memory `mem_reserve 0xb0000000`, `mem_alias 0x10000000`, `mem_stack 0x10000000`, `app_pool 0xCD500000`, `fps_target 60`, `present_interval display`. Shader groups `/redemption/`, `/cero/`, `/d11extra/`; `shader_note` says the profile is provisional.
- **Shader tables:** `shader_map.tsv` (3,586 rows), `shader_pairs.tsv` (91), `shader_facts.tsv`, `bf_want.tsv`, `pso_manifest.tsv`, `pso_pairs.tsv`; `shader_map.tsv.conflicts.tsv` lists 2 conflicts. They are the profile's inputs to the shader chain (`DMSH_CHAIN` / `DMSH_VK_CHAIN`, AGENTS.md); changing them means rebuilding that profile's shaders.
- **Shader source:** RDR keeps its RomFS in 134 Rockstar RPF6 archives (11 GB); the shaders are the `.nvn` effects in `shaders.rpf`. `dm/gfx/tools/rpf6.py` reads the archives; their tables are encrypted, and the key is found in the user's own `main` NSO at extraction time (`find_key`), so no key is in the repository.
- **Game pack:** the user's own dump folder with `base/` (and `updates/<version>/` if any), each with `exefs/` (`main`, `sdk`, `main.npdm`) and `romfs/`, or a `.nup`; `scripts/pack_android.py` builds `<id>-work/android-pack`. Supported build: v262144 (1.0.0).
- **`patch_nso.py` inputs:** each module (`main`, `sdk`) with `--target android`; there is no `dm/games/01007820196A6000/patches.py`, so no registered cuts or observation gates for RDR (only the general rewrites and `dm/tools/sdk_patches.py` for `sdk` where they match its build ID).

## (e) Dependencies on the standalone app ID

| Where | What | Plan |
|---|---|---|
| Build command | `-PnxAppId=seasonsrdr` makes `applicationId dev.nxnative.android.seasonsrdr` (`android/app/build.gradle:335`) | keep as a build choice only; the integrated build uses the main app's ID and selects RDR at run time |
| `android/app/gradle.properties` | `nxAppId=seasons` (the Seasons Peanuts app; `build.gradle` uses it for signing) | unchanged; not RDR-specific |
| `<test folder>\rdr-ab.sh` (outside the repo) | `PKG=dev.nxnative.android.seasonsrdr`, env path `/sdcard/Android/data/<pkg>/files/env.txt` | take the package as an argument or read it from `adb shell pm list packages` |
| Logs and step notes (outside the repo) | paths under `Android/data/dev.nxnative.android.seasonsrdr/` | none needed |
| Phase O Java (`RdrCpuScheduling.standalone`, `dev/peanuts/ui/SeasonsBrand.isRdr`) | compared `getPackageName()` with the literal application ID | RESOLVED: both read `BuildConfig.NX_SZNS_RDR`, set in `build.gradle` from `-PnxAppId` with the conditions of `applicationId`; `dm/tools/tests/test_phase_o_identity.py` keeps Java free of the literal |

The source has no dependency: Java uses `getPackageName()` / `BuildConfig.APPLICATION_ID`, the native host takes its paths from the launcher, and `dm/peanuts/pack_worker/pack_worker.c` matches the `dev.nxnative.android` prefix only.

## (f) Per-game integration plan

**Goal:** in Seasons Peanuts Native, the final switch set applies only when Red Dead Redemption (`01007820196A6000`) is the selected game. No setting is forced on any other game.

**1. The mechanism: a profile key `host_env`** (to add at the merge, `[engine]`).
- `dm/games/<id>/game.tsv` gets a row such as `host_env	DM_RDR_PREWARM_MEM=8 DM_RDR_LOCK_SPIN=1 DM_RDR_COND_SIGNAL=1 DM_VK_PUSH_DELTA=1 …` (KEY=VALUE, separated by spaces).
- `dm/games/game.py` emits `DM_GAME_HOST_ENV` (game-specific builds).
- For the generic host, which Seasons Peanuts Native uses, the runtime profile gains a `host_env` field:
  - `dm/peanuts/profile/profile_rt.h` (`char host_env[512]`);
  - `gen_runtime_profile.py` (field list and writer);
  - `profile_rt.c` (NUL check);
  - `game_profile_generic.h` (`#define DM_GAME_HOST_ENV (g_profile.host_env)`);
  - the dump tests;
  - this changes the profile layout, so bump the profile schema and regenerate the shipped profiles.
- `dm/host/main.c` applies the values at start, the way `fastboot_apply` applies `fastboot_env`: `setenv(key, value, 0)`, so a switch the user set in `env.txt`, the game's settings or `env-<id>.txt` still wins. Each applied value is logged.
- Only RDR's profile has the row, so every other game runs exactly as before.
- Until the key exists, use the per-game file the launcher already reads, which applies only to that title: `env-final.txt` pushed as `files/env-01007820196A6000.txt`, or its lines in RDR's Game settings › Extra environment.

**2. What is general and what is RDR's:**
- **`[engine]`, general code:** every new switch of this fork, in spite of the `DM_RDR_` prefix. None checks the title; each works for any game (a). That covers `PREWARM_MEM`, `LOCK_SPIN`, `COND_SIGNAL`, the telemetry and profiler, the dedups, pass merge, transient and the benchmark.
  - **Safe for every game** (diagnostics that change nothing): `TELEMETRY`, `TELEMETRY_FULL`, `PROF`, `SYNC_VERIFY`, `DRV_BENCH`.
  - **Behaviour switches:** semantics-preserving by design (`LOCK_SPIN`, `COND_SIGNAL`, `FENCE_FAST`, `LC_LAZY`, `ENV_CACHE`, `VB_DEDUP`). Still default off for other games until measured on them.
  - **Tuned to one game's needs:** `PREWARM_MEM=8` reserves 8 staging blocks of memory up front, so it belongs in a profile, not in a global default.
- **`[rdr]`-only:** the RDR profile and its tables (`game.tsv` `fps_target 60`, `present_interval display`, `shader_map.tsv`, `shader_pairs.tsv`), the RPF6 tools, the RDR values of the baseline env (`DM_VK_CHUNK=600`, `CHUNK_PASS=600`, `ENC_SPIN=50`, `ENC_BATCH=8192`, `GPU_FLOOR=0`, `ADPF=0`), and the final `host_env` row itself.
- **Engine-level code added in this work** (all `[engine]` in (b)):
  - `vka_prof.c` (profiler), `vka_bench.c` (benchmark), `vka_rdr.c` (telemetry and wrappers);
  - `vka_enc.c` / `vka_exec.c` / `vka_worker.c` counters;
  - `vka_dev.c` (`FENCE_FAST`, driver report), `vka_mem.c` (`LC_LAZY`), `vka_draw.c` (`ENV_CACHE`, filter counters);
  - `hle_thread.c` (`[rdr-sync]`, `LOCK_SPIN`, `COND_SIGNAL`, `SYNC_VERIFY`);
  - `dm/tools/rdr_prof_symbolize.py`.
  - Before offering any of it upstream, rename `DM_RDR_*` to `DM_*` / `DM_VK_*`.

**3. Validation after the merge.** Run RDR on the same tablet with Turnip v27 r3, after a restart and a 5-minute wait, for about 5 minutes on the same route as `finalA` / `finalB`, with `DM_RDR_TELEMETRY=1`. Check that the log shows the profile's `host_env` lines.

| Check | Where | Match (`finalA` / `finalB`) |
|---|---|---|
| Mean fps | `[rdr-telemetry]` / summary | ≥ 59.4 (59.52 / 59.73) |
| Lowest 300-frame window | summary | ≥ 56 fps (56.2 / 56.6) |
| Windows under 58 fps | summary | ≤ 5 in about 290 s (5 / 3) |
| Hitches ≥ 25 ms | `[longframe]` / summary | ≤ about 15 in 290 s and ≤ 1 a minute after 90 s (8 / 13; 0.3 / 0.9); allocation-caused ≤ 1 |
| Temperatures | thermal summary | CPU ≤ 95 °C, GPU ≤ 83 °C (93–94 / 79–81); thermal status not above 3 |
| Process CPU | summary | about 250 % (255 / 251) |
| GPU busy | `[rdr-gpuparts]` | about 11 ms a frame (11.0 / 10.9) |
| Guest sleeps | `[rdr-sync]` | about 210 a frame with `LOCK_SPIN` (211); about 380 without (379) |
| Visuals | the screen | opening, Armadillo, riding, menus, a cutscene: no missing or flickering geometry, shadows, water or text against the standalone build |
| Other games | one or two other titles | no `host_env` line in their logs; their own numbers unchanged |
| Code checks | (h) | switch tables, Python suite (181 known failures), `t_android_*` (43 pass), the sync stress test with `LOCK_SPIN=1 COND_SIGNAL=1 SYNC_VERIFY=1` |

## (g) Rebasing onto newer Peanuts Native

1. `git fetch origin`; start a branch from the new upstream tip.
2. Replay the Seasons layer (`c0329c9c` … `af8bf8eb`), then `856525fc`, then the commits above in order, with `[engine]` and `[rdr]` kept apart. The patch series in `~/seasons-rdr-releases/patches/` (`engine/`, `rdr/`) are the same commits, for `git am -3`.
3. Expect conflicts in `vka_draw.c`, `vka_tex.c`, `vka_exec.c`, `hle_nvn.c` (both sides edit them). Drop the cherry-picked upstream commits listed in (a) once upstream contains them (`git cherry` shows them as already applied).
4. Upstream's `5089fa48` removes the Switch 2 profiles; RDR is a Switch 1 title, so keep its profile directory.
5. After the rebase: run the checks in (h), rebuild the RDR shaders if the shader chain version moved (AGENTS.md), and A/B the baseline env against the previous release.

## (h) Validation checklist and results so far

| Check | How | Result so far |
|---|---|---|
| Builds | the build command in CLAUDE.md, `nxRdrHotpathO3=false` | every branch tip builds |
| Switch tables | `advanced_switches.py --check`, `env_switches.py --check` | pass |
| Python tests | `dm/tools/tests` | the 26 switch-table tests pass; the full suite has 181 failures on this machine, the same set on every branch since `exp-streaming` (missing tools such as `capstone`) |
| Host tests | `t_android_*` | 43 pass from Blitz4 on (42 before); `t_android_av` does not build here and `t_android_texown` reports a leak, the same on `exp-streaming`; `t_capture` fails its LZFSE check (Apple only). The sync stress test (`t_peanuts_syncstress`, 60 s storms, with stops) passes with `LOCK_SPIN`, `COND_SIGNAL` and `SYNC_VERIFY` on, and its known-bad control is still caught |
| FPS | `[rdr-telemetry]`, 300-frame windows | final pair: `finalA` 59.52, `finalB` 59.73 mean, minimum windows 56.2 / 56.6 fps; all runs 57.7–59.7 (i) |
| Hitches | `[longframe]` ≥ 25 ms | final pair: `finalA` 8, `finalB` 13 in about 290 s (0.3 / 0.9 a minute after 90 s); noisy: same settings gave 7 to 51 (i) |
| Temperatures | thermal zones | every run: CPU 92–95 °C, GPU 76–84 °C, skin 45–50 °C, thermal status up to 3 within 2–3 minutes; no switch so far changed that |
| CPU | process CPU | 215–274 % of a core |
| Visuals | look at the screen; `[rdr-transient] backed out`, `[rdr-merge]` | no reports of visual changes for the tested switches; the untested ones (c) need a visual check, `DM_RDR_PASS_MERGE_VERIFY` first |
| GPU work | `[rdr-gpucost]`, `[rdr-redundant]` | GPU busy ~12 ms of 16.7; ~100 passes and ~100 barriers a frame; 18–30 passes a frame restarted on the same targets (~700 MiB a frame); 5 depth-only 1600x1600 passes (~14 % GPU) |

## (i) Final on-device results

All runs: Adreno 750 tablet, `rdr-ab.sh` (each run = `env-fixed.txt` plus only the listed changes, pushed, the tablet cooled, then played; summaries in `<test folder>\<run>-summary.txt`). Driver Mesa Turnip v27 r3 unless the run is a `drv-*` run. "Hitches" = frames of 25 ms or more; "after 90 s" leaves out the load and first scene.

**Test-method caveats.**
- Runs of the same settings vary a lot. `blitzbase`, `blitzbase2` and `cleanbase` are the same config (`DM_RDR_PREWARM_MEM=8`) and gave 7, 51 and 14 hitches.
- Most runs are 2–5 minutes. Hitches cluster in the first 90 s (load, first scene), so a few seconds of luck changes the count.
- The tablet drifts after repeated runs. `blitzbase2` started at CPU 42 °C and showed 44 hitches/min after 90 s, the same settings that gave 0.4 before. Later runs were therefore made after a restart of the tablet and a 5-minute wait.
- Fps differences under ±0.3 and hitch differences under about ×2 between single runs are within noise. Only `finalA` / `finalB` (about 290 s each, restart and wait before both) are a like-for-like pair.
- Temperatures reach CPU 90–95 °C and GPU 71–84 °C in every run, whatever the switches.

| Run | Changes over `env-fixed.txt` | Played | Mean fps (min window) | Windows < 58 fps | Hitches (after 90 s, per min) | Process CPU | CPU / GPU max °C |
|---|---|---|---|---|---|---|---|
| `base1b` | none (baseline) | 364 s | 59.21 (53.5) | 12 | 14 (0.4) | 245 % | 94 / 80 |
| `d3base2` | none (baseline) | 270 s | 58.99 (54.1) | 13 | 14 (2.3) | 238 % | 94 / 83 |
| `prewarm8` | `PREWARM_MEM=8` | 359 s | 59.37 (55.8) | 11 | 9 (0.2) | 241 % | 95 / 81 |
| `blitzbase` | `PREWARM_MEM=8` | 257 s | 59.57 (55.6) | 5 | 7 (0.4) | 226 % | 92 / 78 |
| `blitzbase2` | `PREWARM_MEM=8` (tablet warm) | 129 s | 57.66 (51.9) | 12 | 51 (44.3) | 255 % | 94 / 84 |
| `cleanbase` | `PREWARM_MEM=8` | 136 s | 59.23 (56.6) | 6 | 14 (10.3) | 254 % | 94 / 81 |
| `gpupair` | + `DM_VK_BAR_SCOPED=1 DM_VK_UB_DEFER_OUTSIDE=1` | 172 s | 58.77 (54.8) | 9 | 20 (7.3) | 242 % | 94 / 80 |
| `imgpool2` | + `IMG_POOL=1` | 160 s | 58.90 (56.6) | 7 | 10 (3.4) | 249 % | 95 / 83 |
| `gpucost` | + `TELEMETRY_FULL=1` | 161 s | 59.21 (55.7) | 6 | 12 (2.5) | 255 % | 94 / 82 |
| `mergeverify` | + `PASS_MERGE=1 PASS_MERGE_VERIFY=1` | 161 s | 59.33 (56.7) | 4 | 11 (4.2) | 246 % | 92 / 75 |
| `merge` | + `PASS_MERGE=1` | 165 s | 58.79 (55.4) | 9 | 23 (5.6) | 261 % | 93 / 81 |
| `spinbo` | + `SPIN_BACKOFF=1` | 166 s | 58.72 (54.8) | 9 | 16 (0.8) | 236 % | 93 / 81 |
| `adpf1` | + `DM_VK_ADPF=1` | 169 s | 58.69 (54.5) | 11 | 33 (15.2) | 265 % | 94 / 82 |
| `drv-v27r3` | `PREWARM_MEM=8`, Turnip v27 r3 | 143 s | 59.42 (56.7) | 3 | 6 (0.0) | 236 % | 92 / 78 |
| `drv-v27r2` | `PREWARM_MEM=8`, Turnip 27.0.0 R2 | 112 s | 59.00 (56.7) | 5 | 11 (8.1) | 228 % | 93 / 77 |
| `drv-axfl3` | `PREWARM_MEM=8`, ARMSX2 Turnip axfl3-005 | 125 s | 59.17 (56.7) | 5 | 4 (0.0) | 228 % | 94 / 78 |
| `drv-wn119p` | `PREWARM_MEM=8`, WN-Turnip 1.19-p | 117 s | 59.09 (56.4) | 4 | 7 (4.4) | 235 % | 94 / 81 |
| `drv-t30purple` | `PREWARM_MEM=8`, PurpleVK T30 | 119 s | 59.15 (56.8) | 5 | 119 (69.1) | 221 % | 93 / 77 |
| `drv-t30purple2` | `PREWARM_MEM=8`, PurpleVK T30 again | 132 s | 59.15 (56.3) | 6 | 9 (5.7) | 244 % | 93 / 79 |
| `b5all` | + `VB_DEDUP FENCE_FAST LC_LAZY ENV_CACHE`, `DM_VK_PACE_PROF=0` | 110 s | 59.25 (56.5) | 4 | 9 (9.2, a 20 s window) | 234 % | 92 / 77 |
| `b7base` | + `PROF=1` | 127 s | 59.21 (56.3) | 4 | 12 (0.0) | 223 % | 90 / 71 |
| `syncboth` | + `LOCK_SPIN=1 COND_SIGNAL=1 PROF=1` | 107 s | 59.22 (56.4) | 4 | 63 (21.1; 57 in the first 90 s) | 204 % | 93 / 76 |
| `syncboth2` | the same again | 110 s | 59.33 (56.7) | 3 | 8 (0.0) | 230 % | 92 / 76 |
| `finalA` | `PREWARM_MEM=8` | 289 s | 59.52 (56.2) | 5 | 8 (0.3) | 255 % | 93 / 79 |
| `finalB` | `PREWARM_MEM=8 LOCK_SPIN=1 COND_SIGNAL=1` | 288 s | **59.73** (56.6) | **3** | 13 (0.9) | 251 % | 94 / 81 |

(`DM_RDR_` is left out of the switch names in the table.) `finalB` started warmer than `finalA` (CPU 36 °C against 31 °C) and reached thermal status 3, while `finalA` stayed at 0.

**Inside the logs** (`[rdr-sync]`, `[rdr-gpuparts]`, per frame, averaged over each run's 300-frame lines):
- With `LOCK_SPIN` + `COND_SIGNAL`, guest waits that sleep in the kernel fall from 379 to 211 (`finalA` → `finalB`; `b7base` 329 → `syncboth2` 200), and futex wakes fall with them.
- About 31 % of spins end in a wake-up (93 of 303 a frame).
- Contention on the host's global lock rises from 77 to 126 a frame, because a spinning thread lets the lock go and takes it again.
- Wakes of threads that were not asleep, the only case `COND_SIGNAL` alone saves, measured 0 in every run.
- GPU busy: 11.0 ms a frame (`finalA`), 10.9 ms (`finalB`).

**Verdicts** (proven good = better in repeated runs, beyond noise; small positive = better in the measures but within noise or mixed; neutral = no difference beyond noise; worse = clearly worse; untested = never A/B-run on the device; no-op = changes nothing in this game):

| Switch | Verdict | Reason |
|---|---|---|
| `DM_RDR_PREWARM_MEM=8` | **proven good** | Allocation hitches 5 and 3 in the baselines, 0–1 in all nine runs with it; best long runs (`prewarm8` 0.2/min, `finalA` 0.3/min after 90 s) |
| `DM_RDR_LOCK_SPIN=1` | small positive | `finalB` against `finalA`: fps +0.21, windows under 58 fps 3 against 5, kernel sleeps −44 %, process CPU −4 %. Hitches 13 against 8, and `syncboth` showed a burst of 57 in its first 90 s that `syncboth2` did not repeat. Global lock contention +64 %. No heat change |
| `DM_RDR_COND_SIGNAL=1` | no-op (harmless) | It saves a futex wake only for a thread that is not asleep, and outside spinning there were none (0 a frame in every run). Kept in the final set because it was tested with `LOCK_SPIN` and costs nothing |
| `DM_RDR_SPIN_BACKOFF=1` | neutral | Process CPU 236 % against about 245 %, fps 58.72, no heat change |
| `DM_VK_ADPF=1` | worse | 15.2 hitches/min after 90 s, the highest process CPU (265 %), no heat change |
| `DM_RDR_PASS_MERGE=1` | neutral | Passes 102 → 76 a frame (`[rdr-merge]`), but fps, hitches and heat within noise; one run 23 hitches and 261 % CPU. `PASS_MERGE_VERIFY` logged no mismatch |
| `DM_VK_BAR_SCOPED=1` + `DM_VK_UB_DEFER_OUTSIDE=1` | neutral | `gpupair` and the earlier single runs: within noise, no heat change |
| `DM_RDR_IMG_POOL=1` | neutral | Two runs, 75 and 10 hitches: no consistent effect |
| `DM_RDR_TELEMETRY_FULL=1` | neutral (diagnostic) | Costs little (`gpucost` within noise) |
| `DM_RDR_VB_DEDUP`, `FENCE_FAST`, `LC_LAZY`, `ENV_CACHE`, `DM_VK_PACE_PROF=0` | neutral | `b5all` (all together, one 110 s run) within noise; `[rdr-binds]` showed few exact repeats to remove |
| `DM_RDR_PROF=1` | neutral (diagnostic) | `b7base` within noise |
| `DM_RDR_PREWARM_REFILL`, `TEX_BUDGET` | worse or noise | Single earlier runs (`texbudget` 31 hitches/min), see (c) |
| `DM_RDR_FRAMERATE`, `DONTCARE`, `AFFINITY`, `UBWC_FIX`, `TRANSIENT`, `BIND_DEDUP`, `QUERY_BOOLEAN`, `DRV_BENCH` | untested | Never A/B-run on the device (`QUERY_BOOLEAN` keeps queries precise for RDR by design; `DRV_BENCH` is a measurement) |

## (j) Recommended final configuration

The final configuration is `<test folder>\env-final.txt`: `env-fixed.txt` plus three switches, with every line commented in the file. It is the configuration of run `finalB`. The code is Blitz7's; nothing is hard-coded on.

**On, added to the baseline:**
- `DM_RDR_PREWARM_MEM=8`: the only switch proven good (allocation hitches).
- `DM_RDR_LOCK_SPIN=1`: small positive in the like-for-like pair. It lowers kernel sleeps; its hitch count is not better.
- `DM_RDR_COND_SIGNAL=1`: a no-op in RDR, kept as tested.

**On, from the baseline** (values tuned before this work and used in every run):
- `DM_VK_PUSH_DELTA=1`, `DM_VK_INSTANCE=1`, `DM_VK_CHUNK=600`, `DM_VK_CHUNK_PASS=600`
- `DM_VK_ENC_SPIN=50`, `DM_VK_ENC_BATCH=8192`, `DM_RDR_ENC_CONSUMER_SPIN=0`
- `DM_VK_GPU_FLOOR=0` (with `_AUTO=2`, `_PERIOD=16.67`, inactive while the floor is 0), `DM_VK_ADPF=0`
- `DM_RDR_IMAGE_CAP_CACHE=1`, `DM_RDR_VBUF_DEDUP=1`
- `DM_RDR_TELEMETRY=1`: a diagnostic, kept so field logs compare. It can go for players.
- Explicit defaults: `DM_VK_REPLAY_NICE=-8`, `DM_RDR_ENC_NICE=-8`, `DM_YIELD_BACKOFF=250:2000`, `DM_SPIN_POLL=2000`, `DM_SPIN=1`, `DM_QOS_MAP=0`

**Off:**
- `DM_VK_ADPF` (worse).
- `PASS_MERGE`, `IMG_POOL`, `SPIN_BACKOFF`, `BAR_SCOPED`, `UB_DEFER_OUTSIDE` (neutral: no reason to carry the risk).
- `VB_DEDUP`, `FENCE_FAST`, `LC_LAZY`, `ENV_CACHE` (neutral).
- `PREWARM_REFILL`, `TEX_BUDGET` (worse or noise).
- All untested switches.
- The diagnostics (`PROF`, `TELEMETRY_FULL`, `SYNC_VERIFY`, `DRV_BENCH`).
- The other dedups (`SSBO/TEX/SAMP/IMG/PUSH_DEDUP`).

Three engine defaults from `a2a3e555` remain on in code (`ENC_PROFILE`, `IMAGE_CAP_CACHE`, `COMBINED_IMEM_QUERY`, see (c)). The final env sets them explicitly: `ENC_PROFILE=0`, `IMAGE_CAP_CACHE=1`, `COMBINED_IMEM_QUERY=0`.

**What to expect:** about 59.5–59.7 fps mean with minimum windows near 56 fps, and under 1 hitch a minute after the first 90 s. Temperatures are unchanged: CPU about 93–94 °C, GPU about 79–81 °C. No switch tried in this work lowered the temperatures. The tablet sits at its thermal limit with this game at 60 fps.

## (k) Drivers

**Baseline: Mesa Turnip v27.0.0-20261122 r3** (Mesa 27.0.0-devel `git-bb986060e0`, Vulkan 1.4.368). Its run (`drv-v27r3`) had the best combination: 59.42 fps, 3 slow windows, 6 hitches, 0 after 90 s, GPU busy 10.3 ms a frame. Keep it.

| Driver | GPU busy a frame (`[rdr-gpuparts]`) | Result |
|---|---|---|
| Turnip v27 r3 | 10.29 ms | baseline |
| Turnip 27.0.0 R2 | 9.86 ms | prime core clocked lower (2.46 GHz mean); 11 hitches; nothing better |
| ARMSX2 Turnip axfl3-005 (Mesa 27.0.0-devel) | 10.54 ms | 4 hitches in 125 s; otherwise the same |
| WN-Turnip 1.19-p (Mesa 26.3 `git-30da39187d`) | 8.77 ms (−15 %; −13 % in the run notes) | one run; fps and heat unchanged (started warm, CPU 58 °C) |
| PurpleVK T30 (Mesa 26.3 `git-62ac221a33`) | 6.30 / 6.87 ms (−39 % / −33 %; −34 % in the run notes) | lower in both runs, so repeatable; first run 119 hitches (69/min, likely first-run shader work), second 9; fps and heat unchanged |

**Caveat on T30:**
- T30 reports a GPU timestamp tick of 33.11 ns (30.2 MHz). v27 r3, R2 and WN report 52.08 ns (19.2 MHz). The logs show this as `GPU time: timestamps at … ns a tick`.
- The host already corrects T30 on the Adreno 650 (`vka_dev.c`, PR #164): there it reports 30.2 MHz but its timestamps count the 19.2 MHz always-on counter. The correction is keyed to the A650 and does not apply to this Adreno 750.
- If T30 does the same on the A750, its real busy time is 6.30–6.87 × 52.08 / 33.11 = 9.9–10.8 ms, the same as v27 r3. That matches the unchanged fps and heat.
- So the T30 "gain" is most likely a measurement artifact and is not shown to be real.
- WN reports the same 19.2 MHz tick as v27, so its −15 % is a like-for-like reading, from one run, with no heat gain.

Confirming either needs a timestamp-against-`CLOCK_MONOTONIC` check on the A750 (the PR #164 method) and repeated WN runs.

