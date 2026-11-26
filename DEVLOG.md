# Development log

## v0.9.2 (Experiment) — Empirical `60–480 Hz` Iso-Shading & Iso-Total-GPU-Compute Refresh Scaling Study

- Added reproducible benchmark suite `scripts/run_refresh_scaling.py` (results in `scripts/refresh_scaling_results.json`) and documented full analysis in `research.md` §9, comparing `60 / 120 / 240 / 480 Hz` at bit-identical timestamp `t = 0.749880 s` on **NVIDIA RTX Spark N1X** (`1280×720`):
  - **Localized motion (`slow_object`, `dynamic_light`)**: hypothesis holds — iso-shading (`32% / 16% / 8% / 4%` = `69,120 tiles/s`) stays flat at **`54.01–57.46 dB`** all the way to `480 Hz`.
  - **Full camera motion (`pan_right`, `full_motion_4d`, `forward_foe`)**: naive coupled `16×16` `480 Hz` degrades **`42.45 → 28.33 dB`** (`-14.1 dB`) and spikes GPU time (`205 → 518 ms/s` at `100%` `ray_bw`) due to four measured walls: (1) sub-tile edge quantization amplification when $\Delta x < 16$ px (causally verified: `4×16` strips recovered **`+5.27 dB`** leading edge at `480 Hz`), (2) `8×` linear `Feeder` overhead (`23.3 → 194.9 ms/s`), (3) SM wave-tail under-occupancy below `~288` tiles/dispatch (`144` tiles took `674 µs` vs. `288` tiles in `650 µs`), and (4) shrinking frame-indexed anchor windows (`267 ms → 33 ms`).
  - **Dual-Cadence Sweet Spot**: `240 Hz (8%)` coupled achieves **`7.0×` less GPU** than `240 Hz` fullscreen (`252.2` vs `1,759.4 ms/s`), while `480 Hz` is best served by **Block 9 dual-cadence** (`60–120 Hz` SM-saturated tile paint + `480 Hz` async late-warp scanout ≈ `243 ms/s`, `16.8×` less GPU than `480 Hz` fullscreen and `+10–14 dB` sharper than coupled `480 Hz`). Live engine verified **`485.2 FPS` (`2.06 ms`)** at `0%` PBR.

## v0.9.2 — Fix close-to-sphere shadow, contact-AO, and moving-object occlusion/block artifacts

- Fixed four coupled artifacts that appeared when standing close to the moving cyan sphere at low tile budgets (`shaders/tile_uarch.hlsl`, `CMakeLists.txt`):
  1. **Unconditional Moving-Sphere Shadow & Contact-AO Invalidation**: removed the `else if (!pixel_light_dirty)` short-circuit that previously skipped `pixel_key_shadow_dirty` for every surface within `3.2 m` of `light1` (causing frozen skylight shadows on nearby brick walls/pillars and frozen SDF contact AO under the sphere when `decoupled_light` reused `static_nrm_target.a` / `prev_key_tag`). Contact AO is now invalidated unconditionally within `2.2 m` of the moving sphere, and both skylight and `light0` shadow cylinders cast by the sphere are checked unconditionally.
  2. **Motion-Compensated Reprojection for Moving Objects (`mat_id == 5u`)**: stopped discarding valid motion-compensated sphere reprojections (`!pixel_moving` previously forced every sphere pixel to `age = 255` flat mip-2 fallback and flooded `bucket 0`, producing rectangular seams across the sphere and starving nearby floor/wall shadow tiles whenever the sphere exceeded the `18%` tile budget). Validly reprojected sphere pixels now keep glossy PBR history (`age` `1..254`, `cache_hit = false`), reserving `bucket 0` strictly for the thin newly disoccluded silhouette rim.
  3. **Cyan `light1` Illumination in `age == 255` Disocclusion Fallback**: added `C1`-windowed `light1` contribution to the fast per-pixel disocclusion fallback so 1-frame newly revealed floor/pillar pixels right behind the sphere match surrounding cyan illumination seamlessly.
  4. **Fair Age-First Bucket Stratification**: aligned moving-object reprojection with the logarithmic `g_max_age_in_tile` staircase (`age >= 6 → bucket 2`, `age >= 3 → bucket 3`, `age >= 2 → bucket 4`, `age >= 1 → bucket 5`) so sphere surfaces and adjacent shadows share bandwidth smoothly with zero starvation.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, close-up sphere captures, and full `scripts/run_quality_harness.py` regression sweep on **NVIDIA RTX Spark N1X** (`1280×720`, `16×16`, `18%` budget):
  - `slow_object`: jumped **`51.13 → 54.41 dB` (`+3.28 dB`)**, seam `1.032×`.
  - `pan_right` (`blur=off`): leading jumped **`40.18 → 43.32 dB` (`+3.14 dB`)**, seam improved **`1.119× → 1.058×`**.
  - `full_motion_4d` (`blur=off`): leading jumped **`41.58 → 43.55 dB` (`+1.97 dB`)**, seam **`1.002×`** (zero visible tile seam).
  - `forward_foe` (`blur=off`): center FOE jumped **`38.72 → 39.33 dB` (`+0.61 dB`)**, close-up sphere & surrounding floor/wall/pillar verified completely free of block seams and ghost shadows.

## v0.9.1 — 1-Hop Authoritative Anchor-Pose Reprojection (`X` / `anchor_reproj`)

- Eliminated chained multi-frame $t_{n-1} \to t_n$ fractional resampling blur during continuous camera motion (`shaders/tile_uarch.hlsl`, `src/renderer.h`, `src/renderer.cpp`, `src/runtime_state.h`, `src/main.cpp`, `src/cli.cpp`, `CMakeLists.txt`):
  1. **16-Slice Authoritative Anchor Ring (`anchor_color_array_` `R10G10B10A2_UNORM`, `anchor_depth_array_` `R32_FLOAT`, `anchor_meta_array_` `R32_UINT`)**: written **only** by `tile_execute_main` on fresh `1×1` authoritative shading (never overwritten by reprojected pixels) into slice `anchor_gen & 15`, so newly shaded leading-edge tiles survive untouched for 15 consecutive frames (`125 ms` at `120 Hz`) without being overwritten by newly entering edges.
  2. **16-Entry Camera Pose Table + Zero-Byte `vis` Tagging**: packed `anchor_slot` (`4` bits) + `has_anchor` (`1` bit) directly into `out_vis_uav` (`R32_UINT`, zero extra per-pixel cache memory) alongside a 16-entry `CameraBasis` + exact `uint32` generation ring inside `TileUarchConstants` (`1,408 B <= 1,536 B`).
  3. **Magnification-Guarded 1-Hop Catmull-Rom Lookup (`tile_feeder_score_main`)**: when a cached pixel has a valid un-wrapped anchor (`< 16` frames old) with matching `(mat_id, gen)`, `< 3.5%` relative depth error, and magnification ratio within `(0.92, 1.05)` (preventing lower-res anchor stretch during forward walks while preserving 100% of pure pan/rotation hits), `tile_feeder_score_main` samples the pristine 0-hop `anchor_color_array` directly via silhouette-guarded 5-tap Catmull-Rom instead of chaining through `prev_color_texture`.
  4. **Controls & CLI**: hotkey `X` and CLI `set <pid> anchor_reproj on|off` + `"anchor_reproj"` in `status` JSON.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, clean D3D12 Debug Layer validation (`anchor_reproj=true` + `async_present=true`, `missed_deadlines=0`, `0` errors), and objective ground-truth PSNR measurements on **NVIDIA RTX Spark N1X** (`1280×720`, `16×16`, `18%` budget):
  - **Direct A/B (`anchor_reproj off → on`, `blur=off`, step 45)**:
    - `full_motion_4d`: whole **`38.94 → 39.73 dB` (`+0.79 dB`)**, leading **`37.65 → 38.84 dB` (`+1.18 dB`)**, `Feeder: 256 → 279 µs`.
    - `pan_right`: whole **`39.30 → 39.63 dB` (`+0.33 dB`)**, leading **`38.00 → 38.47 dB` (`+0.47 dB`)** (un-clamped pan test hit `+1.00 dB` whole / `+1.51 dB` leading).
    - `forward_foe`: whole **`35.24 → 35.41 dB` (`+0.17 dB`)**, center FOE **`38.76 → 41.65 dB` (`+2.89 dB`!)**.
  - **Full Quality Harness (`scripts/run_quality_harness.py` vs. `v0.6.1` chained baseline)**:
    - `pan_right` (`blur=off`): whole **`37.53 → 38.79 dB` (`+1.26 dB`)**, leading **`39.14 → 40.18 dB` (`+1.04 dB`)**, trailing **`36.11 → 37.85 dB` (`+1.74 dB`)**.
    - `full_motion_4d` (`blur=off`): whole **`35.58 → 36.04 dB` (`+0.46 dB`)**, leading **`40.29 → 41.58 dB` (`+1.29 dB`)**, seam ratio **`1.015×`**.
    - `slow_object`: **`51.13 dB`** (`seam=0.966×`); `dynamic_light`: **`56.94 dB`** (`seam=0.930×`).

## v0.9.0 — Block 9: Independent `HIGH`-priority async scanout queue, cooperative preemption time-sliced compute paint, 3-slot atomic publication, and 2-iteration parallax late camera warp (`N` / `async_present`)

- Implemented **Block 9 (Independent Scanout Lane)** decoupling presentation frequency from shading completion (`src/renderer.h`, `src/renderer.cpp`, `shaders/tile_uarch.hlsl`, `shaders/present.hlsl`, `src/runtime_state.h`, `src/main.cpp`, `src/cli.cpp`, `CMakeLists.txt`):
  1. **Dual-Queue D3D12 Multi-Engine Architecture**: separated shading (`Feeder + QueueAdmit + Execute`) onto a dedicated `D3D12_COMMAND_LIST_TYPE_COMPUTE` queue (`paint_queue_`) while keeping presentation on `D3D12_COMMAND_LIST_TYPE_DIRECT` (`D3D12_COMMAND_QUEUE_PRIORITY_HIGH`), backed by a **3-slot lock-free cache ring** (`published_slot_`, `paint_write_slot_`, `last_presented_slot_` with `D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS`, `3×3=9` compute descriptor tables, and GPU-side cross-queue `paint_queue_->Wait` preventing any write-while-reading hazard).
  2. **Empirical Blackwell WDDM Preemption Finding & Cooperative Time-Sliced Async Paint**: initial testing on **NVIDIA RTX Spark N1X** proved that submitting a single monolithic `16.15 ms` `ExecuteIndirect(3,600)` `COMPUTE` dispatch starves even a `PRIORITY_HIGH` `DIRECT` queue (`72.3 FPS`, `reused_presents = 0`) because WDDM/Blackwell does not mid-dispatch preempt a full-GPU compute kernel. Adding a 2-DWORD slice root constant (`b1: exec_tile_offset, exec_use_slice`) and automatic **`<= 2.4 ms` cooperative preemption tile slicing** across `120 Hz` ticks eliminates the starvation while keeping single-shot `ExecuteIndirect` zero-overhead whenever estimated execute time is `<= 2.8 ms`.
  3. **2-Iteration Depth-Parallax Late Camera Reprojection Warp (`present.hlsl`)**: when the `HIGH`-priority scanout queue reuses `published_slot_` between async paint completions, `present_ps` reprojects current camera rays through `published_camera_` using 2 depth-parallax iterations before velocity blur and TPDF dithering.
  4. **Controls & Telemetry**: hotkey `N`, HUD `ASY:ON|OFF`, and CLI `set <pid> async_present on|off` + `async_scanout.{enabled,paint_count,reused_presents,paint_hz}` in `status`.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, clean D3D12 Debug Layer multi-queue execution (`present_count=223`, `reused_presents=8`, `0` errors), and live **`300%` `ray_bw` overload resilience proof** on **NVIDIA RTX Spark N1X** (`1280×720`, `120 Hz` deadline = `8,333 µs`, `full_motion_4d`, `3,600` fullscreen tiles):
  - **Serialized (`async_present=off`)**: collapsed to **`65.9 FPS`** (`15,182 µs` interval, `E=11,867 µs`, `216` missed deadlines, `0` reused presents).
  - **Unchunked Async (`COMPUTE` monolith)**: still WDDM dispatch-starved at **`72.3 FPS`** (`13,835 µs`, `E=16,151 µs`, `0` reused presents).
  - **Sliced Independent Async Scanout (`v0.9.0`, `async_present=on`)**: held locked **`120.0 FPS`** (`8,331 µs` interval, `E=10,102 µs` total across slices) while async shading ran completely decoupled at **`23.6 Hz`** (`302` late-warped reused presents in `3.0 s` — **`5.5:1` scanout-to-paint decoupling**).
  - **Light-Load Auto-Recovery (`0%` load, `18%` 4D, `async_present=on`)**: automatically returned to single-shot `ExecuteIndirect` at **`120.1 FPS`** scanout and **`119.9 Hz`** `paint_hz` (`E=147 µs`).

## v0.8.1 — Compress decoupled static cache 2× (`16 B/px → 8 B/px` octahedral `R8G8B8A8_UNORM`) and document independent-presentation boundary

- Packed `static_base_target` (`sRGB(albedo), roughness`) and `static_nrm_target` (`oct_encode(normal), metallic, ao`) from `R16G16B16A16_FLOAT` down to `DXGI_FORMAT_R8G8B8A8_UNORM` (`shaders/tile_uarch.hlsl`, `src/renderer.cpp`, `CMakeLists.txt`), halving static-cache VRAM footprint (`14.1 MB → 7.0 MB` @ 720p) and memory bandwidth.
- Updated `research.md` §6.5 to explicitly distinguish *selective shading under fixed-rate pacing* from *true asynchronous independent presentation (Block 9)*.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, and unlocked-clock A/B benchmarks on **NVIDIA RTX Spark N1X** (`1280×720`, `dynamic_light`):
  - `18%` budget (`648` tiles): eliminated the `Feeder` copy penalty (`F: 315 → 316 µs`) and cut Execute **`2.38×`** (`E: 195 → 82 µs`, total `502.6 → 482.0 µs`).
  - `100%` budget: **`2.22×` faster shading per tile** (`0.275 → 0.124 µs/tile`, `E: 377 → 209 µs` while shading `1,686` vs `1,369` tiles).

## v0.8.0 — Pillar 4: Decoupled persistent static-surface/AO/skylight cache vs. fast dynamic lighting (`Y` / `decoupled_light`)

- Implemented a two-layer decoupled temporal shading cache (`shaders/tile_uarch.hlsl`, `src/renderer.h`, `src/renderer.cpp`, `src/runtime_state.h`, `src/main.cpp`, `src/cli.cpp`, `CMakeLists.txt`):
  1. **Persistent View-Independent Static Layer (`static_base_target`, `static_nrm_target`, `vis[24..31]`)**: caches `albedo` + `roughness` (`R16G16B16A16_FLOAT`), `normal * (0.25 + 0.75 * ao)` + `metallic` (`R16G16B16A16_FLOAT`), and `8-bit` `key_shadow` (`vis` bits `24..31`, `0` = invalid, `1..255` = valid).
  2. **Fast Decoupled Dynamic-Light Execution Path (`evaluate_dynamic_pbr_from_surface`, hotkey `Y`, CLI `set <pid> decoupled_light on|off`)**: when a static-camera pixel is invalidated only by moving `light0` / `light1` (not by geometry motion or moving sphere skylight shadows), `tile_execute_main` skips both `8×` anisotropic `SampleGrad` texture-array lookups, `compute_sdf_ao` (5 SDF evaluations), and `trace_directional_soft_shadow` (28 SDF occluder marches), evaluating only Cook-Torrance BRDF + dynamic shadows from cached surface state.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, clean D3D12 Debug Layer validation (`present=77, decoupled=True, shaded=648`, `0` errors), A/B benchmarks, and full ground-truth PSNR validation on **NVIDIA RTX Spark N1X** (`1280×720`, unlocked peak clocks):
  - `dynamic_light` (`100%` budget): monolithic `E=292 µs` (`1,344` tiles, `0.217 µs/tile`, `544.9 µs` total) vs. decoupled **`E=179 µs`** (`1,632` tiles, `0.110 µs/tile` — **`1.98×` faster shading per tile**, `483.9 µs` total).
  - `dynamic_light` (`18%` budget, `648` tiles): monolithic `E=154 µs` (`462.3 µs` total) vs. decoupled **`E=92 µs` (`1.67×` faster Execute**, `441.5 µs` total) — also confirming the `research.md` §6.2 bandwidth tradeoff where copying two `R16G16B16A16_FLOAT` cache surfaces adds `Feeder` copy traffic that offsets ALU gains when `E` is already tiny.
  - Ground-truth PSNR (`scripts/run_quality_harness.py`): `dynamic_light` **`60.43 dB`** (`seam=0.777×`), `slow_object` **`50.99 dB`**, `full_motion_4d` leading **`38.90 / 41.00 dB`** (`seam=0.981×`), `forward_foe` center FOE **`31.91 / 39.24 dB`** (`seam=1.003×`).

## v0.7.0 — Phase E2: Linear thread flattening for non-square strips and Hierarchical `16×16` + `4×4` sub-tile dirty bitmasks (`16x16h`)

- Completed the Phase `E2` Tile Size & Shape µarch upgrade (`shaders/tile_uarch.hlsl`, `src/runtime_state.h`, `src/renderer.cpp`, `src/main.cpp`, `src/cli.cpp`, `CMakeLists.txt`):
  1. **Linear Thread Flattening (`tile_feeder_score_main`, `tile_execute_main`)**: replaced 2D `(lx += 8, ly += 8)` loops with linear `pix_i = local_linear; pix_i < tile_w * tile_h; pix_i += 64` indexing, eliminating 50% SIMD lane waste on `4×16` and `16×4` strips.
  2. **Hierarchical `16×16` Macro-Tile + `16-bit` (`4×4`) Sub-Tile Dirty Bitmask (`TileShape::hier_16x16` / `16x16h`, hotkey `S`, CLI `set <pid> tile_shape 16x16h`)**: `tile_feeder_score_main` builds a wave-ORed `16-bit` (`4×4`) dirty bitmask packed into `tile_candidate_meta_uav` bits `0..15` (zero extra VRAM/SRAM), and `tile_execute_main` compacts only active dirty `4×4` sub-tiles across all 64 lanes (`100%` wave occupancy, skipping clean sub-tiles inside dirty macro-tiles).
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, and full 8-shape Phase `E2` sweep on **NVIDIA RTX Spark N1X** (`1280×720`, unlocked peak clocks, real PBR + 3 soft-shadow lights + 5-tap AO, `18%` budget):
  - **`4×16` strip flattening win**: dropped from `859.6 µs` (`E=285 µs`) to **`328.4 µs`** (`E=25 µs`) in `slow_object` and **`331.6 µs`** (`E=31 µs`) in `full_motion_4d` (**`2.59×` speedup**).
  - **`16x16h` hierarchical sub-tile win**: achieved the **lowest invalidation amplification of all 8 shapes** (`1.09×` in `slow_object`, `8,192` shaded px vs. `10,240` for `16×16` and `14,336` for `32×32`), cutting Execute time **`1.53×`** (`84 → 55 µs`) in `slow_object` and **`1.58×`** (`134 → 85 µs`, `493.4 µs` total) in `full_motion_4d` while keeping directory SRAM at **`84.4 KB`** (`4×` smaller than `8×8`).
  - `8×8` remained fastest in `slow_object` (`300.6 µs`, `amp=1.19×`, `337.5 KB` SRAM), while `32×32` was slowest (`701–872 µs`, `amp=1.92×`, only `165` workgroups under-filling SMs).

## v0.6.1 — Deterministic ground-truth reference PSNR and tile-boundary seam evaluation harness

- Added `scripts/run_quality_harness.py` (zero-dependency `Pillow` + deterministic CLI `fixed_dt_us=8333` + `reset` + `step N` + `capture`) comparing exact same-timestamp `18%`-budget Tile µarch frames against `100%` fullscreen unblurred ground-truth reference frames (`overlay=off`, `tile_grid=off`).
- Measured objective quality and seam ratios on **NVIDIA RTX Spark N1X** (`1280×720`, `16×16` tiles, `18%` budget, real PBR + 3 soft-shadowed lights + 5-tap AO, `scripts/quality_harness_results.json`):
  - `slow_object`: **`54.24 dB`** whole-frame PSNR (`border_mae=0.00`, `interior_mae=0.00` — essentially lossless).
  - `dynamic_light`: **`63.16 dB`** whole-frame PSNR, seam ratio **`0.923×`** (zero visible tile lighting seams).
  - `pan_right` (`blur=on / off`): whole `34.58 / 37.53 dB`, **leading edge `37.71 / 39.14 dB`**, trailing `33.93 / 36.11 dB`, seam ratio **`1.030× / 1.114×`**.
  - `full_motion_4d` (`blur=on / off`): whole `31.25 / 35.58 dB`, **leading edge `39.83 / 40.29 dB`** (`+6.01 dB` over blurred trailing `33.82 dB`), seam ratio **`0.979× / 1.017×`**.
  - `forward_foe` (`blur=on / off`): whole `27.21 / 28.80 dB`, **center FOE `31.96 / 40.36 dB`**, seam ratio **`1.002× / 1.020×`**.

## v0.6.0 — Closed-Loop EWMA Budget Governor (Block 7), Auto-Bypass, and Camera-Cut Stress Trigger

- Implemented Block 7 of the 9-block Tile µarch (`src/runtime_state.h`, `src/simulation.h`, `src/main.cpp`, `src/renderer.cpp`, `src/cli.cpp`, `CMakeLists.txt`):
  1. **Closed-Loop EWMA Budget Governor (`BudgetGovernor`, hotkey `H`, CLI `set <pid> governor on|off`)**: tracks EWMA fixed overhead (`F + Q + P`) and per-tile execution cost (`E / shaded_tiles`), estimates full-frame GPU cost (`est_full_us`), and dynamically slews the tile admission cap (`5%–100%`) to hold total GPU time under `58%` of the display deadline (`~4.8 ms` at `120 Hz`).
  2. **Auto-Bypass Hysteresis**: below `20%` of deadline (`exit > 28%`), promotes effective budget to `100%` fullscreen so trivial/light workloads never pay a persistent-caching penalty.
  3. **Budgeted Camera-Cut Convergence & Stress Trigger (hotkey `C`, CLI `cut <pid>`)**: added `trigger_camera_cut()` cycling 4 distinct viewpoints with `discontinuity = true`; fixed `Renderer::render_and_present` so `cache_reuse_enabled` respects `tile_budget_pct` even on `discontinuity` frames (preventing `Cut+0` deadline spikes), and added Emergency Coarse Mode clamping on overload cuts.
  4. **HUD & CLI Exposure**: HUD line 2 displays `GOV:MAN|AUTO|BYP`; CLI `status` reports `governor.{enabled,bypass,effective_budget_pct,est_full_us}` and supports `set <pid> budget <1..100>` alias.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, and live `NVIDIA RTX Spark N1X` (`1280×720`, `120 Hz`) governor tests:
  - Light load (`0%` synthetic): `effective_budget_pct=100%`, `120.2 FPS`.
  - Heavy `150%` `ray_bw` overload: governor dynamically throttled budget to keep `mean_gpu = 3,600 µs` and held **`118.7 FPS`** (vs. `67.0 FPS` fullscreen collapse).
  - `100%` camera cut under `150%` overload: Emergency Coarse clamp engaged (`65%` cap, `0` evicted) holding **`119.5 FPS`** right through the cut.

## v0.5.3 — Eliminate 8-bit light banding, shadow penumbra rings, and blocky tile-light seams

- Eliminated gradient banding, shadow-edge stepping, and occasional blocky tile updates during moving-light sweeps (`shaders/present.hlsl`, `shaders/tile_uarch.hlsl`, `CMakeLists.txt`):
  1. **1-LSB Triangular-PDF Output Dithering (`present.hlsl`)**: applied 2-tap Interleaved Gradient Noise TPDF dithering (`(dither_a - dither_b) / 255.0`) after sRGB encoding right before HUD compositing, eliminating 8-bit `R8G8B8A8_UNORM` quantization banding across dark walls, fog, and light falloffs.
  2. **Smooth `C1` Windowed Falloff + Exact Radius Invalidation (`tile_uarch.hlsl`)**: upgraded `light0` and `light1` attenuation to `(1 - (d/r)^2)^2` reaching exact `0.0` with zero derivative at `r`, and matched `tile_feeder_score_main` invalidation to exact `1.0 × r` so receding lights never leave frozen outer rings.
  3. **Jittered Smoothstep Shadow Penumbras**: added per-pixel IGN sub-step start jitter, lowered min march clamp (`0.015 m` / `0.018 m`), and applied Hermite `smoothstep` penumbra shaping to `trace_soft_shadow` and `trace_directional_soft_shadow`, removing shadow-edge marching bands.
  4. **Light-Urgency Priority Stratification + XOR-Rotated Morton Admission**: added `g_max_light_urgency` (`0..255`) so the bright illumination core and moving shadow footprints take `bucket 3` (120 Hz every-frame updates, zero lag/blockiness), while faint outer falloff rotates fairly across `bucket 4–5` using a bijective per-frame XOR-rotated Morton index (`frame_xor & ~3u`) that preserves `2×2` cache locality while eliminating static quadrant seams.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, and live `16×16` (`59.7%` cached) + `32×32` (`44.1%` cached, `F:0.41 E:0.18 P:0.03 ms`) `dynamic_light` captures on **NVIDIA RTX Spark N1X** showing smooth, band-free, block-free lighting and shadow gradients.

## v0.5.2 — Boost depth-aware motion blur to 13-tap cinematic shutter span (`present.hlsl`)

- Restored pronounced, realistic photographic motion blur in `shaders/present.hlsl` (`CMakeLists.txt` `0.5.2`) while keeping full depth-bilateral silhouette protection and zero onion-skin ghosting:
  - Upgraded the display-only velocity blur from 9 taps (`±4`) to **13 taps (`±6`)** with a wider shutter span (`0.0036` per tap, `~55 px` full streak at peak motion), earlier speed engagement (`motion_speed > 0.10`, `1.8×` ramp), smoother leading-edge-to-trailing (`smoothstep(0.45, -0.35)`) and FOE radial (`smoothstep(0.12, 0.55)`) feathering, and `0.85×` IGN sub-tap jitter.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, and live visual captures on **NVIDIA RTX Spark N1X** (`1280×720`, `120 Hz`):
  - `full_motion_4d` (`speed=0.771`, `present: 170 µs`): razor-sharp `1×1` PBR leading edge seamlessly transitioning into pronounced silky horizontal motion blur across the trailing half with zero ghost lines.
  - `forward_foe` (`speed=0.907`, `present: 184 µs`): crisp FOE center with pronounced radial peripheral motion blur and clean depth-isolated passing silhouettes.

## v0.5.1 — Fix ball-interior camera pass-through NaN/clipping, `light1` self-shadowing, Aaltonen soft shadows, corner fireflies, and effective-radius light invalidation

- Refined lighting quality, shadow accuracy, and camera-object pass-through stability (`shaders/tile_uarch.hlsl`, `src/renderer.cpp`, `CMakeLists.txt`):
  1. **Clean Camera Pass-Through for Ball, Lamp & Solid Geometry**: primary raymarching (`scene_distance_primary`) now starts at a `0.08 m` near-clip plane, cleanly skips the ball when `length(camera_position - ball_center) < 0.88` (and lamp `< 0.32`), marches cleanly past any negative interior SDF instead of breaking at `t = 0`, guards `view_dir` with `rsqrt(max(dot, 1e-6))`, and sanitizes `aces_tonemap` against `NaN`/`Inf` so passing straight through the sphere never produces black/NaN flashes or corrupts the persistent cache.
  2. **Restored `light1` Cyan Sphere Light & Shadows**: `trace_soft_shadow` previously marched to `max_dist - 0.14` toward `light1` (`ball_center`), hitting the `0.72 m` sphere itself and returning `shadow1 = 0.0` everywhere. Adding `target_stop_radius` (`0.78` for `light1`, `0.20` for `light0`) restored the sphere's cyan floor/pillar illumination and cast pillar shadows.
  3. **Aaltonen Quadratic Penumbra Soft Shadows**: upgraded `trace_soft_shadow` and `trace_directional_soft_shadow` to Sebastian Aaltonen's improved SDF penumbra estimator with geometric `ndotl > 0` culling and `0.045 m` normal offset, eliminating shadow banding and grazing self-shadow acne.
  4. **Zero Floor-Wall Corner Fireflies & Clean Architectural Wall/Ceiling UVs**: replaced finite-difference normals on room planes and the sphere with exact `analytic_or_sdf_normal`, orthonormalized `TBN`, clamped single-bounce GGX specular (`<= 6.0`), strengthened corner `spec_ao *= ao`, and mapped brick wall UVs cleanly so ceiling panels never display wall trim stripes.
  5. **Effective-Radius Light Invalidation (`light0: 6.5 m`, `light1: 3.2 m`, `0.84×/0.86×` effective invalidation radius)**: stopped wasting tile budget on invisible `< 0.5%` edge falloff tiles, cutting `dynamic_light` light-dirty tiles from `3,459 → 1,447` and raising cache reuse from `11.2% → 64.6%` (`slow_object`: `93.3%` cached, `evicted = 0`).
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, and live visual captures on **NVIDIA RTX Spark N1X** (`1280×720`, `120 Hz`, `16×16` tiles, `18%` budget):
  - `slow_object`: **`3,360 / 3,600` (`93.3%`) cached**, `240` shaded, `0` evicted, zero corner fireflies, crisp warm + cyan + skylight soft shadows.
  - `dynamic_light`: **`2,153–2,326 / 3,600` (`60–65%`) cached**, `648` shaded, cyan sphere glow + sweeping warm lamp pillar shadows verified cleanly.
  - `forward_foe` ball pass-through: `614` shaded, `0` evicted, zero `NaN`/clipping glitches.

## v0.5.0 — Full multi-light ray-marched soft shadows, 5-tap SDF contact AO, Schlick-Fresnel corridor IBL, ACES Filmic PBR, and shadow-footprint tile invalidation

- Upgraded lighting, shadows, and PBR material response (`shaders/tile_uarch.hlsl`, `src/renderer.cpp`, `CMakeLists.txt`) to full physically based shading with real-time shadows on every light source:
  1. **Three Shadow-Casting Lights**:
     - **Overhead Architectural Skylight (`trace_directional_soft_shadow`, 24 steps)**: traces interior occluders (`scene_distance_occluders`: all 5 pillars, moving sphere, right-side rail) so every pillar, rail, and the hovering sphere casts crisp soft-penumbra shadows across the wet concrete floor and walls.
     - **Sweeping Warm Tungsten Lamp (`light0`, radius `8.0 m`, 28-step soft shadow)**: casts long sweeping dynamic pillar and sphere shadows across the brick walls, floor puddles, and ceiling.
     - **Cyan Sphere Accent Light (`light1`, radius `4.0 m`, 20-step soft shadow)**: casts cool cyan shadows around passing pillars.
  2. **5-Tap Multi-Scale SDF Contact AO (`compute_sdf_ao`)**: grounds pillar bases, floor-wall seams, ceiling corners, and the hovering sphere with realistic crevice occlusion (`0` cost on cached tiles).
  3. **Energy-Conserving Cook-Torrance GGX PBR + Roughness-Aware Schlick-Fresnel IBL (`sample_corridor_env`) + ACES Filmic Tonemapping**: added procedural corridor skylight-strip IBL reflections with Lagarde specular occlusion (`spec_ao`) so wet floor puddles, brushed metallic wall trim, riveted hazard plates, and the carbon-weave sphere exhibit crisp physically based specular highlights and deep shadow contrast, matched across both `tile_execute_main` and the `pixel_age == 255` fast disocclusion fallback.
  4. **Analytical Moving-Sphere Shadow-Footprint Invalidation**: `tile_feeder_score_main` tests whether each pixel falls inside the moving sphere's current or previous directional skylight shadow cylinder or `light0` shadow cone, dirtying only the exact tiles under the moving shadow so shadows glide with zero trails while `~78%` of the corridor stays cached in `slow_object`.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, visual captures (`slow_object` and `dynamic_light`), and real PBR+Shadows GPU benchmarks on **NVIDIA RTX Spark N1X** (`1280×720`, `16×16` tiles, `load=0%` with zero synthetic stress):
  - `dynamic_light`: Fullscreen PBR+Shadows `848 µs` (`exec: 568 µs`) vs. Tile-Cached `369 µs` (`exec: 121 µs`, **`4.69×` shading speedup**, **`2.30×` net GPU speedup**).
  - `full_motion_4d`: Fullscreen PBR+Shadows `835 µs` (`exec: 541 µs`) vs. 4D Leading-Edge `409 µs` (`exec: 129 µs`, **`4.19×` shading speedup**, **`2.04×` net GPU speedup**).
  - `slow_object`: `2,814 / 3,600` tiles (`78.2%`) cached while the sphere and both of its cast shadows update cleanly at `120.0 FPS`.

## v0.4.2 — Eliminate disocclusion ghosting, Catmull-Rom silhouette bleed, and onion-skin motion blur

- Fixed four compounding disocclusion and motion-blur artifacts exposed during forward-walk (`7` / `forward_foe`) occlusion-to-disocclusion transitions (`shaders/tile_uarch.hlsl`, `shaders/present.hlsl`, `src/renderer.h`, `src/renderer.cpp`, `CMakeLists.txt`):
  1. **Silhouette-Guarded Catmull-Rom Reprojection**: previously, `sample_catmull_rom_5tap` sampled `±2 px` across depth and material discontinuities on cache-hit pixels, pulling foreground/background colors across silhouette edges (e.g., cyan sphere bleeding onto passing pillars) and smearing them temporally via IIR feedback. Now `tile_feeder_score_main` checks the `±2` material neighborhood and `±1` depth neighborhood around `prev_coord`, falling back to exact point-sampled `prev_color_texture.Load` on silhouette boundaries and skipping Catmull-Rom altogether on uncached pixels.
  2. **Per-Pixel Fast PBR Disocclusion Fallback**: replaced the blocky `4×4` mip-4 `groupshared` writeback loop (and `coarse_material_tint` edge mismatches) with a per-pixel mip-2 albedo + hemisphere + unshadowed `light0` fast PBR fill for `pixel_age == 255` pixels, guaranteeing zero occluder color bleed and zero `4×4`/`8×8` coarse seams while also eliminating the second pass barrier (`feeder` dropped from `~950 µs` to `~283–355 µs`).
  3. **Disocclusion Repair Exemption & Gentler FOE Falloff**: previously `forward_foe` hard-starved `51.5%` of the viewport (`length(tile_ndc) > 0.78`) and left over half of the `18%` shading budget unused (`277 / 648` shaded, `evicted = 0`) while disoccluded surfaces behind passing pillars stayed unshaded. Softened `foe_alignment` falloff (`0.68`) and `starve_threshold` (`0.14` in FOE mode) and exempted disoccluded/moving tiles (`expected_lifetime > 0.12`) into `bucket 0–2` so newly revealed silhouettes snap to `1×1` PBR immediately while rotational sweeps (`full_motion_4d`) still starve `~27%` trailing edge.
  4. **Depth-Aware, Spatially Feathered 9-Tap Dithered Velocity Blur**: bound `depth_target` as `t2` in `shaders/present.hlsl` (`present_descriptors_per_slot = 3`) and replaced the binary-tile 5-tap `10 px`-spaced blur (which created 5 discrete "onion-skin" ghost stripes across passing pillars and spheres) with a depth-bilateral (`exp(-rel_d * 10.0)`), spatially feathered 9-tap IGN-jittered directional blur.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, clean D3D12 Debug Layer run (`present=96, shaded=648, starved=188`, `0` errors), and before/after visual frame captures of `forward_foe` on **NVIDIA RTX Spark N1X** (`1280×720`, `120 Hz`, `16×16` tiles, `18%` budget):
  - `forward_foe`: `shaded=648 / 3,600` (`18.0%`, up from idle `6.4–8.8%`), `starved_trailing=184–187` (`5.1%` extreme rim vs. `51.5%`), GPU `feeder: 283–347 µs`, `queue: 3–4 µs`, `execute: 47–68 µs`, `present: 68–83 µs`; visual captures confirm zero onion-skin stripes, zero pillar-to-rail seams, and zero sphere-to-pillar silhouette bleed.
  - `full_motion_4d`: `shaded=648`, `starved_trailing=980` (`27.2%` trailing edge preserved).

## v0.4.1 — Fix priority starvation (age-escalated fair bucket scheduling) and PBR mip-4 coarse seeding

- Fixed stale coarse tile blocks observed after movement under `32×32` tiles and `18%` budget (`shaders/tile_uarch.hlsl`, `CMakeLists.txt`):
  1. **Anti-Starvation Priority Tiering (`bucket 0..7`)**: previously, continuous moving-light updates in the center of the screen re-dirtied the same `~18%` of tiles into `bucket 0–1` every frame, permanently starving uncached (`age == 255`) outer/left-wall tiles and even partially evicting tiles on the moving sphere. Now uncached `age == 255` tiles strictly own `bucket 0–1` (moving objects/center in `bucket 0`, outer uncached in `bucket 1`, clearing all coarse blocks within 1–5 frames after any movement), post-motion resampled blurry tiles occupy `bucket 2–3`, and incremental light-dirty tiles (`pixel_light_dirty` no longer inflates `blur_debt`) climb a logarithmic `g_max_age_in_tile` staircase (`0 → 1 → 2 → 4 → 8 → 16` across `bucket 7 → 2`) so every deferred tile rotates fairly with strictly bounded max age and zero Morton-order livelock.
  2. **PBR Mip-4 Coarse Fallback Seeding**: replaced flat `fallback_surface_color` inside `tile_feeder_score_main`'s coarse fallback with a cheap mip-4 fetch from `pbr_albedo_array` + matching tonemap curve so transient 1-frame coarse tiles blend seamlessly with surrounding PBR bricks, wet slate, and hazard metal.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, and live `32×32` `18%` budget transitions on **NVIDIA RTX Spark N1X** (`1280×720`, `120 Hz`, `PBR:ON`, `LINV:ON`):
  - `full_motion_4d` (`32×32`): `shaded=165, cached=10, coarse=492, starved=253`.
  - Transition to `manual` (camera still, moving sphere + moving `light0` active): clears immediately to `coarse=0, starved=0, cached=680–687 / 920` (`74%` cached vs. `6.1%` before fix), with `evicted=68–75` rotating cleanly across `232–239` light-invalidated tiles.
  - Transition to `slow_object`: `coarse=0, evicted=0, cached=829 / 920` (`90.1%`).
  - `dynamic_light` (`18%` budget): `coarse=0, cached=515 / 920, light_inv=405, evicted=240` (zero stale coarse blocks).

## v0.4.0 — Tile-based Cook-Torrance GGX PBR lighting, 512×512×4 mipmapped D3D12 Texture2DArray materials, dynamic soft shadows, and per-tile light/specular invalidation

- Upgraded the Tile µarch execution kernel (`shaders/tile_uarch.hlsl`, `src/renderer.h`, `src/renderer.cpp`, `src/simulation.h`, `src/main.cpp`, `src/cli.cpp`, `src/runtime_state.h`) to real tile-based PBR shading and hardware texture filtering:
  1. **Mipmapped 2D PBR Texture Arrays (`create_pbr_textures`)**: generates and uploads two `512×512 × 4 slices × 10 mips` `DXGI_FORMAT_R8G8B8A8_UNORM` `Texture2DArray` resources (`pbr_albedo_array_`, `pbr_normal_rough_array_`) covering tiled concrete with glossy wet puddles, architectural brickwork with brushed metal trim, industrial hazard-striped metal with rivets, and carbon-weave clearcoat tech panels, complete with Sobel tangent-space normal maps and box-filtered mip chains.
  2. **Compute `SampleGrad` (8× Anisotropic) + Cook-Torrance GGX PBR + Ray-Marched Soft Shadows**: `tile_execute_main` computes analytical screen-space UV differentials (`ddx_uv`/`ddy_uv`) for 8× anisotropic `SampleGrad` sampling, evaluates metallic-roughness GGX BRDF + hemispheric env specular, and marches 24-step soft shadows for a warm moving dynamic lamp (`light0`) plus a cool cyan sphere accent light (`light1`).
  3. **Per-Tile Light-Volume & Specular Invalidation (`I` / `light_inval`, `8` / `dynamic_light`, `J` / `pbr`)**: `tile_feeder_score_main` checks active/previous light bounding spheres (`light0` `5.0 m` warm sweeping shadow lamp, `light1` `2.8 m` cyan sphere light) and camera translation over glossy surfaces (`mat_id` 1 & 4), dirtying only tiles touched by moving lights/shadows while leaving unlit static tiles cached (`0` PBR shading cost). Exposed `tile_uarch.light_invalidated` in CLI `status`.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds (all 5 SM 6.0 DXIL shaders), Debug D3D12 Debug Layer clean pass (`dynamic_light`: `2,895 / 3,600` = `80.4%` cached, `691` light-invalidated tiles, `1.08×` invalidation amp, `execute: 76 µs`, `0` D3D12 errors), and Release real-PBR benchmarks on **NVIDIA RTX Spark N1X** (`1280×720`, `16×16` tiles, `load=0%` with zero synthetic stress):
  - `slow_object`: Fullscreen PBR `543.7 µs` (`exec: 218 µs`) vs. Tile PBR `400.4 µs` (`exec: 49 µs`, **`4.45×` shading savings**, `1.36×` net; `3,342 / 3,600` = **`92.8%` cached**, `258` tiles shaded covering sphere + cyan light pool).
  - `dynamic_light`: Fullscreen PBR `456.4 µs` (`exec: 190 µs`) vs. Tile PBR `411.9 µs` (`exec: 118 µs`, `1.11×` net at `25%` budget; `40–80%` of room cached depending on lamp depth).
  - `full_motion_4d`: Fullscreen PBR `505.6 µs` (`exec: 296 µs`) vs. Tile PBR `360.9 µs` (`exec: 33 µs`, **`8.97×` shading savings**, `1.40×` net).

## v0.3.1 — Instant `G` / `tile_grid` toggle to view the clean rendered image without tile grid or update-highlight flicker

- Added a dedicated 1-key **`G`** toggle (`tile_grid_enabled`, CLI `set <pid> tile_grid on|off`) across `src/runtime_state.h`, `src/renderer.h`, `src/renderer.cpp`, `shaders/present.hlsl`, `src/main.cpp`, `src/cli.cpp`, and `README.md`.
- Toggling `G` off immediately switches the display compositor to the pure rendered image (`VIEW:CLEAN` in HUD), stripping away tile borders, colored update flashes, and the shifted-gaze ring while keeping live telemetry active; toggling `G` back on restores the previously selected diagnostic view.

## v0.3.0 — Auto-Calibrated `%`-of-Deadline Load Controller (`alu` & `ray_bw`), `F1–F5` presets, and `1%–150%` scaling proof

- Added a two-point peak-boost **Auto-Calibrated `%`-of-Deadline Load Controller** (`LoadCalibrator` in `src/main.cpp`), dual load models in `shaders/tile_uarch.hlsl` (`alu` compute math vs. `ray_bw` 12-step multi-ray AO/shadow marches + `prev_color`/`prev_depth` texture fetches), hotkeys (`F1–F5` for `1%/25%/50%/99%/150%`, `K` to switch `alu`/`ray_bw`), CLI controls (`set <pid> load_pct`, `set <pid> load_kind`, `calibrate <pid>`, `resize <pid> <w> <h>`), and automated benchmark script `scripts/run_load_scaling_sweep.ps1`.
- Engineering surprise caught and solved during calibration:
  - Initial `iters=0` vs. `probe` calibration under 120 Hz deadline pacing mis-estimated slope by `~2.5×` because the RTX Spark N1X stayed in low-power idle clocks at `iters=0` (`769 µs` vs. `265 µs` boosted) and boosted ~3× only under heavy load. Switching calibration to unpaced **two-point high-load slope calibration** (`high_iters` first to lock peak boost P-state, then `mid_iters`) locked clean linear calibration (`alu`: `2,589 µs/kiter`; `ray_bw`: `3,852 µs/kiter`).
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, and full `1% / 25% / 50% / 99% / 150%` scaling sweep on **NVIDIA RTX Spark N1X** (`1280×720`, `16×16` tiles, `120 Hz` `8.33 ms` target):
  - **`alu` (`1% → 150%`)**:
    - `1%` (`0` iters): Fullscreen `264.7 µs` vs. `4D Lead 18%` `271.1 µs` (`0.98×` — slight zero-load penalty) vs. `Slow` `243.1 µs` (`1.09×`).
    - `25%`: Full `1,604.6 µs` vs. `4D Lead` `537.5 µs` (`2.99×`) vs. `Diff` `407.6 µs` (`3.94×`) vs. `Slow` `340.4 µs` (`4.71×`).
    - `50%`: Full `3,096.6 µs` vs. `4D Lead` `439.3 µs` (`7.05×`) vs. `Diff` `492.1 µs` (`6.29×`) vs. `Slow` `434.3 µs` (`7.13×`).
    - `99%`: Full `5,742.6 µs` vs. `4D Lead` `1,015.9 µs` (`5.65×`) vs. `Diff` `798.2 µs` (`7.19×`) vs. `Slow` `621.0 µs` (`9.25×`).
    - `150%`: Full `9,230.9 µs` (exceeds `8.33 ms`) vs. `4D Lead` `1,640.9 µs` (`5.63×`) vs. `Diff` `1,040.1 µs` (`8.87×`) vs. `Slow` `829.3 µs` (`11.13×`).
  - **`ray_bw` (multi-ray + texture bandwidth, `1% → 150%`)**:
    - `1%`: Full `270.4 µs` vs. `4D Lead` `297.5 µs` (`0.91×` — confirms zero-load penalty) vs. `Diff` `299.9 µs` (`0.90×`).
    - `25%`: Full `2,432.7 µs` vs. `4D Lead` `626.3 µs` (`3.88×`) vs. `Diff` `508.4 µs` (`4.79×`) vs. `Slow` `439.2 µs` (`5.54×`).
    - `50%`: Full `4,211.6 µs` vs. `4D Lead` `1,235.6 µs` (`3.41×`) vs. `Diff` `743.4 µs` (`5.67×`) vs. `Slow` `597.2 µs` (`7.05×`).
    - `99%`: Full `9,282.9 µs` (breaks `8.33 ms`) vs. `4D Lead` `2,534.9 µs` (`3.66×`) vs. `Diff` `1,124.4 µs` (`8.26×`) vs. `Slow` `991.3 µs` (`9.36×`).
    - `150%`: Full `11,645.6 µs` vs. `4D Lead` `3,048.1 µs` (`3.82×`) vs. `Diff` `1,743.5 µs` (`6.68×`) vs. `Slow` `1,362.0 µs` (`8.55×`).
  - **`120 Hz` Deadline-Paced Overload Proof (`ray_bw 150%`)**: Fullscreen collapsed to **`67.0 FPS`** (`14,933 µs`), while **`4D Leading-Edge (18%)`** held **`120.0 FPS`** (`8,332 µs`).

## v0.2.2 — Add live Fullscreen vs. Persistent Cache toggle (`U` / `cache_reuse`) and apples-to-apples GPU scaling sweep

- Added `cache_reuse` toggle (`U` hotkey and CLI `set <pid> cache_reuse on|off`) across `src/runtime_state.h`, `src/renderer.h`, `src/renderer.cpp`, `src/main.cpp`, `src/cli.cpp`, and `README.md` so 100% fullscreen (`3,600 / 3,600` tiles) updates can be benchmarked directly against persistent diff-only and 4D leading-edge modes on the same pipeline.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, and a 5-point shader-load scaling sweep on **NVIDIA RTX Spark N1X** (`1280×720`, `16×16` tiles, `pacer=unlocked`, 40-frame mean total GPU µs):
  - `stress=0`: Fullscreen `273 µs` (`exec: 40 µs`) vs. `LEAD_4D 18%` `264 µs` (`1.03×`) vs. `DIFF_DIRTY` `256 µs` (`1.07×`) vs. `SLOW_OBJ` `248 µs` (`1.10×`) — fixed `~220–245 µs` Feeder/Present floor dominates trivial shaders.
  - `stress=8`: Fullscreen `857 µs` vs. `LEAD_4D` `410 µs` (`2.09×`) vs. `DIFF_DIRTY` `346 µs` (`2.48×`) vs. `SLOW_OBJ` `321 µs` (`2.67×`).
  - `stress=16`: Fullscreen `1,402 µs` vs. `LEAD_4D` `433 µs` (`3.24×`) vs. `DIFF_DIRTY` `373 µs` (`3.76×`) vs. `SLOW_OBJ` `330 µs` (`4.25×`).
  - `stress=32`: Fullscreen `2,691 µs` vs. `LEAD_4D` `691 µs` (`3.89×`) vs. `DIFF_DIRTY` `458 µs` (`5.88×`) vs. `SLOW_OBJ` `397 µs` (`6.78×`).
  - `stress=64`: Fullscreen `5,100 µs` (`exec: 5,434 µs`) vs. `LEAD_4D` `1,195 µs` (`4.27×`, `exec: 888 µs`) vs. `DIFF_DIRTY` `681 µs` (`7.49×`) vs. `SLOW_OBJ` `498 µs` (`10.24×`, `exec: 258 µs` — `21×` shading reduction).

## v0.2.1 — Enforce Authoritative History Firewall (display-only velocity blur + per-pixel `blur_debt` post-motion sharpening wave)

- Fixed persistent post-motion blur exposed during interactive manual camera moves (`shaders/tile_uarch.hlsl`, `shaders/present.hlsl`, `src/main.cpp`, `CMakeLists.txt`):
  1. **History Firewall Enforcement**: moved directional velocity motion blur strictly into the read-only presentation pass (`shaders/present.hlsl`) for `COARSE_BLUR` and `STARVED_TRAILING` tiles while `motion_speed > 0.20`, so display-time blur never feeds back into the authoritative persistent cache (`out_color_uav`).
  2. **Per-Pixel Resampling & Blur Provenance (`blur_debt` in `out_vis_uav` bits `16..23`)**: pixels resampled sub-pixel during camera motion accumulate `blur_debt` (`0..255`), and coarse/uncached pixels carry `age = 255, blur_debt = 255`. The moment camera motion settles (`!full_camera_moving`), all tiles with `blur_debt > 0` automatically enter the Priority Queue (highest blur debt + center-first) and sharpen back to native `1×1` (`age = 0, blur_debt = 0`) over ~5–6 refreshes before settling back to ~1.4% moving-object-only shading.
  3. **HUD Line 3 Fit**: shortened hotkey hint line in `src/main.cpp` so all 7 shortcuts fit inside 64 columns without clipping.
- Verified zero code comments (`0` matches), zero-warning ARM64 Release + Debug builds, and live post-motion sharpening convergence on **NVIDIA RTX Spark N1X** (`1280×720`, `120 Hz`, `18%` budget): freezing mid-sweep (`full_motion_4d`, `shaded=648, cached=276, coarse=1686, starved=990`) triggered an immediate center-out sharpening wave (`+15 ms`: `shaded=648, cached=1944, evicted=1008`) that converged to **`3,600 / 3,600` sharp native `1×1` cached tiles (`shaded=0, coarse=0`) within ~35–42 ms** (~5 refreshes).

## v0.2.0 — Interactive 4D Leading-Edge Tile µarch Demo (Feeder, 4D Scorer, 8-Bin Morton Queue, Indirect Execution, Live Tile Shapes & CLI)

- Bootstrapped the first live Direct3D 12 Tile µarch demo using shared Windows ARM64 D3D12, DWM deadline pacer, NEON math, and 5×7 bitmap HUD patterns from `Frame Warp Lab`:
  - `shaders/tile_uarch.hlsl`: 3-pass SM 6.0 compute pipeline supporting dynamic `(tile_w, tile_h)` shapes (`16×16`, `8×8`, `32×32`, `4×16`, `16×4`, `8×16`, `16×8`) inside a single preallocated `R32G32_UINT` Tile State Directory:
    1. `tile_feeder_score_main`: ping-pong persistent tile cache reprojection, `4×4` coarse + directional velocity blur fallback, and explicit **4-Dimension Priority Scoring** (`E` Visual/Motion Error, `G` 4-Way Shifted Leading-Edge Gaze, `L` Expected Screen Lifetime / Cache ROI, `T` Temporal/Deceleration Urgency) with automatic trailing-edge starvation.
    2. `tile_queue_admit_main`: 8-bin GPU priority-bucketed queue with 2D Morton Z-order spatial coalescing, deadline budget eviction, `ExecuteIndirect` arg generation, and hardware-style µarch counters.
    3. `tile_execute_main`: GPU `ExecuteIndirect` `1×1` shading of admitted tiles only, resetting pixel provenance `age = 0` and bumping `published_version`.
  - `shaders/present.hlsl`: composites `tiles_4d` (cyan/gold freshly shaded tiles, amber coarse-blur tiles, crimson starved trailing edge, dim cached tiles, shifted-gaze ring), `final`, `priority_4d`, and `dims_split` (live 4-quadrant `E / G / L / T` split) plus 4-line HUD & 128-frame frametime graph.
  - `src/simulation.h`, `src/renderer.h`, `src/renderer.cpp`, `src/main.cpp`, `src/cli.cpp`: live `SPACE` toggle between `slow_object` (only changed tiles around the slow moving sphere light up) and `full_motion_4d` (4-direction `Right → Left → Up → Down` full-screen sweep lighting up only leading-edge tiles), plus `1–7` direction modes, `S` live tile-shape switching, `V` view cycle, `B` budget cycle, `L` leading-edge A/B toggle, `F` coarse-blur toggle, and full JSON CLI (`start`, `instances`, `status`, `trace`, `set`, `toggle`, `pause`, `resume`, `reset`, `step`, `capture`, `stop`).
- Implementation surprise caught and resolved via live telemetry:
  - `tile_execute_main` initially reported `shaded_pixels: 0` because `tile_indirect_args_uav_` was transitioned to `D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT` while `tile_execute_main` simultaneously wrote `shaded_pixel_count` via UAV; splitting out a dedicated 12-byte `tile_dispatch_args_buffer_` for `ExecuteIndirect` resolved the state hazard cleanly with zero D3D12 Debug Layer errors.
- Verified zero code comments (`0` matches across `src/` and `shaders/`), zero-warning ARM64 Release + Debug builds (all 5 SM 6.0 DXIL shaders), and live CLI runs on **NVIDIA RTX Spark N1X** (`1280×720`, nominal `120 Hz`, `smoothed_present_interval_us ≈ 8,322 µs`):
  - `slow_object` (`16×16`, `86.4 KB` directory SRAM): **`3,550 / 3,600` tiles cached (`98.6%`)**, **`50` tiles shaded (`1.39%`, moving object only)**, `0` coarse, `0` starved, `dirty_pixels: 8,388`, `shaded_pixels: 12,800` (`1.53×` invalidation amp), GPU pass times `feeder: 604 µs`, `queue: 4 µs`, `execute: 19 µs`, `present: 56 µs`.
  - `full_motion_4d` (`16×16`, `18%` budget): **`648 / 648` (`100%`) admitted jobs on leading edge**, `1,671` coarse velocity-blurred interior tiles, **`990` (`27.5%`) trailing-edge tiles starved**, `421` evicted, `shaded_pixels: 165,888` (`2.47×` amp), GPU `feeder: 629 µs`, `queue: 6 µs`, `execute: 32 µs`, `present: 72 µs`.
  - `full_motion_4d` (`4×16` vertical strip): observed `feeder` jump from `629 µs → 1,144 µs` because `[numthreads(8, 8, 1)]` leaves `lx >= 4` idle on 4-wide strips; flattening thread indexing linearly (`local_linear % tile_w, local_linear / tile_w`) is queued for the `E2` tile-shape sweep.
- Limitations: procedural analytic raymarching scene (rasterized Visibility Buffer + surface-space cache comparison is planned for `E5`); physical display scanout verification requires interactive PresentMon/FrameView capture.

## v0.1.1 — Prioritize 9-block Tile µarch and Tile Size/Shape research in experiment plan

- Elevated the **Tile Microarchitecture** to top priority across `research.md` and `experiment-plan.md`, specifying all 9 hardware-emulated D3D12 SM 6.0 blocks (Front-End Feeder, On-Chip Tile State Directory SRAM, Prioritization Engine, 8–16 Bin Priority-Bucketed Queue + Deadline Evictor, JobType/Morton Coalescer, Typed Job Execution Units, Closed-Loop Budget Governor, Atomic Tile Version Controller + History Firewall, and Reserved Warp/Scanout Lane).
- Added a dedicated **Tile Size & Shape Research Matrix** (`E2`) comparing square sizes (`4×4`, `8×8`, `16×16`, `32×32`), motion-aligned rectangular strips (`4×16`, `8×16`, `16×4`, `16×8`), eccentricity quadtrees, staggered bricks, and **Hierarchical `16×16` macro-tiles with `4×4` sub-tile dirty bitmasks** across 6 explicit µarch metrics (invalidation amplification, directory SRAM KB, scheduler µs, wave/execution efficiency, DRAM sector bandwidth, and tile-boundary seams).
- Bumped `CMakeLists.txt` to `0.1.1`; documentation-only plan refinement (no runtime shader/C++ behavior changed).

## v0.1.0 — Project bootstrap, build skeleton, and falsification-first research plan

- Created **Continuous Render Lab** on the Desktop matching the repository layout, Windows ARM64 C++20 / D3D12 / HLSL SM 6.0 (`dxc.exe`) toolchain, optional `third_party/streamline/` detection, `.gitignore`, and engineering/observability standards (`AGENTS.md`) of `Frame Warp Lab`.
- Authored initial architecture and planning documents (`research.md`, `experiment-plan.md`, `test-scene.md`) and minimal compiling skeleton.
- Verified zero-warning Windows ARM64 Release build (`MSVC 19.44`, Windows SDK `10.0.26100.0`, `dxc.exe` SM 6.0) and live CLI smoke tests on `NVIDIA RTX Spark N1X`.
