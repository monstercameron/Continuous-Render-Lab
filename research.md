# Continuous Render Lab: research and architecture

Research started 26 November 2026 as a dedicated architectural spin-out from `Frame Warp Lab`. Where `Frame Warp Lab` established D3D12 deadline pacing, late camera reprojection, DLSS-G integration, and visibility-guided selective tile repainting (`PAR`), **Continuous Render Lab** investigates a deeper architectural shift: **treating the display as a continuously evolving, error- and velocity-driven image rather than a sequence of atomic frames**.

Every architectural claim in this document is a **hypothesis to test**, not a proven hardware win.

---

## 1. Core thesis: human-vision-inspired continuous rendering

Conventional GPUs try to maximize completed atomic frames per second. A display-driven continuous renderer treats **display refresh cadence as a hard constraint** and **perceptual visual error as the optimization variable** within a fixed compute budget:

1. **Small moves / high stability:** Unchanged tiles persist across refreshes, allowing 100% of available shading throughput to funnel into the small fraction of tiles that actually changed (moving objects, dynamic lighting, disoccluded edges).
2. **Large / high-velocity moves:** Rather than stalling the display clock or producing ugly mosaic tile pop-in when most of the screen invalidates simultaneously, the renderer shifts its fixed budget into a **coherent coarse average / blur** across the frame (analogous to camera motion blur and retinal photoreceptor integration), holding smooth cadence with zero holes until velocity drops.
3. **Leading-edge motion priority:** During large or moderate motion, compute priority is **not** distributed uniformly or strictly radially around dead center—it concentrates on the **leading edge of motion**, where human gaze anticipates incoming detail and where freshly shaded tiles will live longest in the cache.
4. **Decoupled temporal layers:** Visibility, camera transforms, dynamic shading, diffuse surface lighting, shadows, reflections, and global illumination do not need to share a single monolithic frame rate, provided temporal phase mismatches are explicitly bounded and measured.

---

## 2. Human vision science grounding (and its key trap)

Designing a renderer around persistence of vision requires distinguishing three distinct human eye behaviors:

### What works in our favor
- **Spatiotemporal Contrast Sensitivity Function (CSF):** Photoreceptor integration (~20–50 ms) makes high spatial frequencies invisible when an image slides across the retina at high angular velocity. Dropping spatial shading resolution during fast camera whips aligns with biology.
- **Saccadic suppression & post-saccade convergence:** During fast eye jumps, visual acuity drops sharply and recovers ~30–50 ms after fixation lands. At **240–480 Hz** (`4.17–2.08 ms`/refresh), a 4–6 refresh coarse-to-fine convergence takes only **16–25 ms**—potentially underneath conscious perception. At **60 Hz** (`16.67 ms`/refresh), the same 5-refresh convergence takes **83 ms** and looks visibly blurry. High refresh rate is therefore an enabler, not just a target.
- **Anticipatory gaze (leading-edge focus):** During camera turns, human gaze leads the rotation into the incoming side of the viewport. During forward travel, gaze locks near the **Focus of Expansion (FoE)** while the periphery rushes past.

### The critical trap: smooth pursuit vs. screen velocity
- **Screen-space velocity is NOT retinal velocity.**
- During a **fast whip-pan (> ~40–50°/sec)**, motion exceeds the eye's smooth-pursuit ceiling. Retinal slip is high, so coarse shading + blur looks natural.
- During a **moderate pan or strafe (~10–35°/sec)**, the player's eyes lock onto a doorway, enemy, or landmark (**smooth pursuit**). Relative to the screen, the object moves fast; relative to the **retina**, its velocity is **zero**. If the renderer naively blurs based on camera velocity alone, the player perceives "vaseline smear" (the classic TAA/motion-blur complaint).
- **Architectural consequence:** Without eye tracking, aggressive coarse blurring must be gated to **above-pursuit velocities**, **outer periphery**, and **trailing edges**—while protecting moderate-speed tracked regions and pre-warming the leading edge on deceleration. With eye tracking (XR), true retinal velocity unlocks aggressive blur everywhere outside the tracked target.

---

## 3. Leading-edge motion priority and cache-lifetime ROI

Prioritizing the leading edge of motion creates a rare alignment between **perceptual importance** and **cache economics**:

| Motion geometry | Leading edge (high priority) | Trailing edge (starve / coarse) |
| :--- | :--- | :--- |
| **Camera turn** (e.g., panning right) | Incoming right viewport margin + gaze zone shifted ahead of center | Exiting left margin (about to leave viewport in 1–3 refreshes) |
| **Forward travel** (running / driving) | Focus of Expansion (vanishing point dead ahead where new detail scales up) | Outer screen borders rushing radially off-screen |
| **Moving object** (crossing a still camera) | Object body & leading silhouette (smooth-pursuit target) | Disoccluded background wake behind object (coarse fill first, refine over 2–3 ticks) |

### Candidate tile priority function

$$\text{Priority}(t) = \frac{\text{VisualError}(t) \times \text{ShiftedGazeWeight}(t, \vec{\omega}) \times \text{ExpectedScreenLifetime}(t, \vec{v})}{\text{EstimatedCost}(t)}$$

- **`VisualError(t)`**: Uncached provenance (`age = 255`), disocclusion, coarse-tier status (`4×4`/`2×2`), lighting/shadow invalidation, or spatial/temporal contrast error.
- **`ShiftedGazeWeight(t, \vec{\omega})`**: Soft foveal spotlight shifted ahead of screen center in the direction of camera angular velocity $\vec{\omega}$ (or toward the Focus of Expansion during forward translation).
- **`ExpectedScreenLifetime(t, \vec{v})`**: Predicted milliseconds before tile $t$ exits the viewport given screen-space flow $\vec{v}$. Approaches `0` on the trailing edge (automatic starvation) and peaks on the leading edge (maximum cache reuse across upcoming refreshes).

### Deceleration pre-warming (avoiding mid-flick waste)
During a violent 180° flick (`500+ °/sec`), tiles entering at the start of the spin will scroll off-screen before the turn ends:
- **Accelerating / peak whip velocity:** Paint incoming leading-edge tiles at **coarse tier (`4×4` or `2×2`)** for zero holes and low cost.
- **Decelerating / settling turn:** Immediately promote the leading edge and shifted gaze destination to **full `1×1` shading** so the region where the player's eyes land is already sharp the exact millisecond the camera stops.

---

## 4. Tile Microarchitecture (9-Block Execution Model)

Making display-driven continuous rendering viable in hardware (and faithfully emulating it in D3D12 compute + `ExecuteIndirect` / Work Graphs) requires nine explicit µarch blocks—not just a job list and a queue:

1. **Front-End Visibility & Invalidation Feeder:** runs every display tick to emit fast visibility/motion vectors, anchor-pose reprojection residuals, disocclusion masks, lighting/shadow revision deltas, and camera velocity tier (`static`, `smooth_pursuit`, `whip_pan`, `cut`).
2. **On-Chip Tile State Directory (Metadata SRAM):** separates the tiny per-tile control state (`16–32 bytes/tile`, ~`130–260 KB` at `1080p` `16×16`, which **does** fit in on-chip L1/SRAM) from the large persistent pixel backing store (`120–240 MB` in VRAM). Stores `current_tier`, `age (0..255)`, `anchor_pose_id`, `geo_rev`, `light_rev`, `dirty_subtile_mask`, `expected_lifetime`, and `published_version`.
3. **Prioritization Engine:** scores every active tile using `Error × ShiftedGaze(ω) × ExpectedScreenLifetime(v) / Cost`, applying leading-edge focus, trailing-edge starvation, smooth-pursuit protection, and deceleration pre-warming.
4. **Priority-Bucketed Queue & Deadline Evictor:** replaces pointer-chasing CPU heaps (`O(log N)`) with a GPU-native **8–16 bin priority bucket queue** (single-pass wave histogram + prefix sum → contiguous compacted indices). Overflow lower-priority bins are evicted cleanly at the deadline so no unbounded backlog ever accumulates.
5. **Job Coalescer & Morton Spatial Batcher:** sits between Queue and Execution Units, grouping admitted jobs by **`JobType`** (eliminating SIMT wave divergence) and **Morton/Z-order tile index** (preserving L1/L2 texture-cache locality across neighboring tiles).
6. **Typed Job Execution Units:** execute homogeneous tile kernels: `COARSE_4X4_AVG` (guaranteed fallback on cuts/whips), `REFINE_2X2`, `REFINE_1X1`, `SPECULAR_VIEW`, and amortized `LIGHT_SHADOW_UPDATE`.
7. **Budget Governor & Deadline Watchdog:** tracks EWMA execution cost (`µs` per job type), dynamically computes the per-refresh admission cap `K`, and flips the queue into **Emergency Coarse Mode** when dirty-tile bursts exceed budget.
8. **Atomic Tile Version Controller & History Firewall:** double-buffers tile writes and atomically bumps `published_version` only on completion (zero half-painted tile tearing), while guaranteeing temporary coarse blurs and warped display outputs never overwrite authoritative cache entries.
9. **Reserved Warp & Scanout Lane:** dedicated high-priority GPU lane (D3D12 `HIGH`-priority queue; dedicated fixed-function silicon in hardware) reading only committed tile versions so shading bursts can never starve presentation.

---

## 5. Tile Size and Shape Architecture Research

Tile geometry directly governs **directory SRAM size**, **invalidation amplification (false sharing)**, **SIMT wave occupancy**, **2×2 quad derivative alignment**, **DRAM cache-line coalescing**, and **leading-edge wrapping efficiency**. Rather than assuming `16×16` squares are optimal, Continuous Render Lab explicitly benchmarks both **size** and **shape**:

### Candidate sizes (square baseline @ 1080p)

| Tile Size | Pixels / Tile | NVIDIA Warps (32) | Tiles @ 1080p | Directory SRAM (24 B/tile) | Key Tradeoff |
| :--- | :---: | :---: | :---: | :---: | :--- |
| **`4×4`** | 16 | 0.5 (underfills warp) | 129,600 | ~3.11 MB | Minimal false sharing, but huge SRAM + queue/scheduling overhead. |
| **`8×8`** | 64 | 2.0 (exact fit) | 32,400 | ~778 KB | 4× less silhouette over-invalidation than `16×16`; exact 1 AMD wave / 2 NVIDIA warps. |
| **`16×16`** | 256 | 8.0 | 8,160 | ~196 KB | Fits on-chip SRAM easily; matches D3D12 VRS Tier 2 (`16×16`); 4× worse edge false sharing than `8×8`. |
| **`32×32`** | 1,024 | 32.0 | 2,040 | ~49 KB | Lowest scheduler cost, but severe over-invalidation along thin edges and slow turns. |

### Candidate shapes & hierarchical fabrics

| Tile Shape / Structure | Architectural Hypothesis | Likely Strengths | Likely Weaknesses |
| :--- | :--- | :--- | :--- |
| **Square (`8×8`, `16×16`)** | Isotropic baseline | Best perimeter-to-area ratio, optimal 2D Morton/DRAM swizzle, clean `2×2` quad mip derivatives. | Over-invalidates along thin vertical panning edges and silhouettes. |
| **Vertical strip (`4×16`, `8×16`)** | Motion-matched to horizontal yaw (dominant in FPS/3D turns) | Wraps vertical leading-edge entry strips and vertical pillar disocclusions with 2–4× less wasted shading. | Worse on vertical pitch turns; narrower horizontal DRAM burst width unless 2D-swizzled. |
| **Horizontal strip (`16×4`, `16×8`)** | Scanout- and row-burst-aligned | Aligns with horizontal DRAM cache lines and potential scanline-order deadlines. | Severe over-invalidation during horizontal camera panning. |
| **Hierarchical `16×16` macro-tile + `16-bit` (`4×4`) sub-tile mask** | **Leading hardware candidate:** decouple scheduling granularity from shading granularity | Keeps directory tiny (`~200 KB`) and queue fast (`8,160` macro-tiles @ 1080p), while Execution Units skip clean `4×4` sub-tiles inside dirty macro-tiles! | Slightly more complex sub-tile compaction inside the shading kernel. |
| **Eccentricity quadtree (`8×8` inner + `16×16`/`32×32` outer)** | Foveal / Focus-of-Expansion spatial hierarchy | Fine granularity where gaze lands, coarse scheduling in periphery, 100% power-of-2 addressing. | Cross-level neighbor seam handling at `8×8 ↔ 16×16` boundaries. |
| **Staggered brick / hexagonal** | Perceptual seam breaking | Breaks straight vertical tile boundaries visually. | Breaks power-of-2 addressing, Morton locality, and DRAM sector alignment (STBN phasing over square grids likely beats it for free). |

### Six µarch metrics used to choose the winning geometry
1. **Invalidation Amplification Ratio:** `shaded_pixels / truly_dirty_pixels` across `turn_sweep`, `strafe_parallax`, and `forward_foe`.
2. **Directory SRAM Footprint (KB):** total metadata bytes at `1080p`, `1440p`, and `4K`.
3. **Front-End + Queue Scheduling Overhead (µs):** histogram + prefix-sum + coalescer time vs. tile count.
4. **Execution Efficiency (µs per 1,000 shaded pixels):** measures SIMT wave fill and L1/L2 texture locality.
5. **DRAM Sector Bandwidth Proxy:** estimated bytes transferred accounting for 64B/128B cache-line alignment.
6. **Seam Visibility Metric:** edge-gradient / PSNR delta specifically along tile boundaries vs. tile interiors.

---

## 6. Five hard engineering constraints to confront head-on

Analytical models (e.g. `20% tiles + 10% overhead = 3.33× speedup`) fail unless five physical and graphics constraints are measured and solved explicitly:

1. **Screen-space tiles do not stick to geometry:**
   - Moving the camera by half a tile splits every `16×16` screen tile across 4 previous tiles.
   - Chaining frame-to-frame warps ($t_{n-1} \to t_n$) compounds bilinear resampling blur on small moves.
   - **Mitigations to benchmark head-to-head:** (a) **Anchor-pose reprojection** (warp from original unwarped shading timestamps, tracking per-tile source pose) with TCSF sharpening, vs. (b) **Surface-space / texture-space shading cache + high-Hz Visibility Buffer** (decoupling persistence from the screen pixel grid entirely).
2. **Amdahl's Law & DRAM bandwidth vs. ALU:**
   - Primary surface shading is only 30–50% of a real frame; visibility, skinning/BVH, post-processing, UI, and warp passes still run at display cadence.
   - Conventional mobile TBDR saves power because tile SRAM is tiny and transient. A **persistent** full-screen cache at 1440p (`~3.7M px × 32–64 B ≈ 120–240 MB`) cannot fit in on-chip SRAM—it lives in VRAM/DRAM, so reading/warping/writing it at 240–480 Hz can bottleneck memory bandwidth on handhelds/iGPUs.
   - Tile-granularity amplification (a 2-pixel disocclusion dirtying a whole `16×16` tile) and guard bands (`+26.6%` pixels for a 1-px border, `+56.3%` for 2-px) eat directly into theoretical savings.
3. **Temporal phase mismatch & view-dependent invalidation:**
   - Pure camera rotation preserves world-space view vector $\mathbf{V} = \text{normalize}(\mathbf{P}_{\text{cam}} - \mathbf{X})$, so static diffuse and specular shading remain largely valid.
   - Camera **translation** (strafing/walking) changes $\mathbf{V}$ across the whole scene, shifting glossy specular highlights and opening depth disocclusions along every foreground edge.
   - Decoupling shadows (15–30 Hz) or reflections (15–60 Hz) from moving geometry (240 Hz) risks visible shadow detachment and stale reflections unless diffuse (view-independent, long lifetime) is separated from direct specular/dynamic shadows (view-dependent, fast cadence).
4. **Worst-case provisioning (1% lows):**
   - Average-case savings collapse if 95% of tiles dirty simultaneously on a camera cut or explosion. Coarse-to-fine velocity-adaptive fallback is the explicit architectural answer—and must be tested on worst-case cuts, not just smooth steady pans.
5. **Hardware & Windows display-stack reality:**
   - GPUs depend on coherent SIMT wave occupancy and L1/L2 texture locality; irregular per-tile priority queues must use wave compaction and coarse buckets (e.g., 8-bin histograms + `ExecuteIndirect`), not fine-grained dynamic preemption.
   - **Critical architectural distinction (Selective Shading vs. True Asynchronous Continuous Presentation):** Submitting `Feeder → Queue → Execute → Present` on a single serialized command list only proves *selective shading under fixed-rate pacing* — a pathological shading overrun can still stall presentation. Proving **true continuous presentation (Block 9)** requires physically separating tile painting onto an asynchronous `COMPUTE` queue (publishing atomically into committed cache slots) from a dedicated `HIGH`-priority `DIRECT` scanout queue that independently late-warps the latest committed slot onto every display refresh even when the paint queue overruns by `3–5×`.
   - Scanout-aware beam-racing introduces rolling-shutter skew on fast horizontal pans and is blocked on standard Windows 11 WDDM `FLIP_DISCARD` swap chains + buffering monitor TCONs (treat scanout racing as an analytical/XR-only reference tier, not a Windows desktop claim).

---

## 7. Carry-over empirical baselines from Frame Warp Lab (`v0.19.0–v0.24.0`)

On the local target machine (**Windows 11 ARM64, NVIDIA RTX Spark N1X**), `Frame Warp Lab` already established several critical ground truths that inform this lab:
- **PAR selective tile compute works at heavy shader loads, but has a crossover floor:** At `1080p` `stress=32–64`, `15%` PAR beat `67%` spatial upscaling (`+2.29 dB`) and VRS Tier 2 (`+3.38 dB`) at `5–7×` faster GPU time (`4K` `stress=64` reached `4.82×` standalone and `12.24×` stacked with zero-alloc DRS). However, at `stress=0` (cheap shaders), fixed full-res visibility + 3-pass dispatch overhead made PAR `1.5–2.9×` *slower* than native rendering.
- **Unshaded provenance (`age = 255`) + `4×4` coarse fallback is mandatory:** Without an explicit unshaded sentinel and coarse fallback, `5%` budgets and `100%` camera cuts suffered massive dark voids (`15.18 dB` on `Cut+0`); adding `4×4` coarse-to-fine lifted `Cut+0` to `28.95 dB` and converged to `39.18 dB` in `25 ms` at 240 Hz.
- **Zero-allocation sub-rect backing survives resolution shifts:** Per-frame DRS inside fixed backing textures ran `0` reallocations and preserved temporal caches across scale changes.

Continuous Render Lab starts from those hard-won lessons and pushes into the **next architectural questions**: leading-edge + expected-lifetime scheduling, velocity-adaptive coarse blur vs. smooth pursuit, deceleration pre-warming, screen-space vs. surface-space persistence, decoupled lighting frequencies, and bandwidth-honest equal-compute comparisons.

---

## 8. Relevant literature and architectural precedent

| Reference | Core mechanism | Relevance to Continuous Render Lab |
| :--- | :--- | :--- |
| **Frameless Rendering** (Bishop et al., 1994; Zagier, 1997) | Asynchronous pixel updates decoupled from frame presentation; formalized spatial scatter vs. velocity. | Historical origin; we replace random scatter with reprojection + velocity-adaptive coarse fallback. |
| **Detail to Attention** (Cater et al., EGSR 2003) | Task-driven inattentional blindness for selective detail allocation. | Grounds foveal and task-directed priority weighting. |
| **Adaptive Frameless Rendering** (Dayal et al., EGSR 2005) | Closed-loop spatiotemporal error-guided sampling with adaptive temporal filtering. | Direct precedent for error-driven tile budgeting and recency-weighted persistence. |
| **Decoupled Sampling** (Ragan-Kelley et al., SIGGRAPH 2011) | Separates visibility sampling rate from shading rate. | Foundation for Visibility Buffer + decoupled shading frequency. |
| **Texture-Space Shading** (Burns / NVIDIA, 2018) & **FastAtlas** (2025) | Persists shading in object/surface atlases across camera motion. | Primary alternative to screen-space persistent tiles to test head-to-head. |
| **Temporally Dense Ray Tracing** (Andersson et al., NVIDIA HPG 2019) | Interleaved `4×4` sub-tile shading at 240+ Hz relying on human temporal integration. | Directly tests whether rapid partial convergence fuses perceptually at high refresh rates. |
| **Temporal Resolution Multiplexing** (Denes & Mantiuk, IEEE TVCG 2019) | TCSF-bounded temporal sharpening compensating coarse/warped refreshes. | Guides detail recovery during coarse-to-fine convergence. |
| **STBN Masks** (Wolfe et al., EGSR 2022) | 3D Spatiotemporal Blue Noise for visually invisible refresh phasing. | Prevents crawling scan bands during progressive refinement. |
| **PatchEX** (Dixit & Sarangi, ACM TOG 2025) | Authoritative vs. synthesized history firewall + parallel patch extrapolation. | Enforces non-recursive provenance so warped/coarse blurs never poison long-term caches. |

---

## 9. Empirical Refresh-Rate Scaling Study (`60–480 Hz` Iso-Shading & Iso-GPU-Compute)

To test the hypothesis that higher display refresh rates (`240–480 Hz`) improve continuous-rendering coherence and efficiency under a **constant GPU compute budget** (rather than a constant per-refresh tile budget), we benchmarked `60`, `120`, `240`, and `480 Hz` on **NVIDIA RTX Spark N1X** (`1280×720`, `16×16` tiles, `v0.9.2`, [`scripts/run_refresh_scaling.py`](scripts/run_refresh_scaling.py), [`scripts/refresh_scaling_results.json`](scripts/refresh_scaling_results.json)) at the **bit-exact same wall-clock timestamp `t = 0.749880 s`** (`45 × 16,664`, `90 × 8,332`, `180 × 4,166`, `360 × 2,083 µs`) against a single `100%` fullscreen reference frame.

### 9.1 Iso-Shading Quality Sweep (`69,120 tiles/sec` across all frequencies)

Holding shading throughput strictly constant (`32% @ 60 Hz`, `16% @ 120 Hz`, `8% @ 240 Hz`, `4% @ 480 Hz` = `69,120` shaded tiles/sec):

| Scenario (`blur=off`) | `60 Hz (32%)` | `120 Hz (16%)` | `240 Hz (8%)` | `480 Hz (4%)` | Outcome |
| :--- | :---: | :---: | :---: | :---: | :--- |
| **`slow_object`** (whole) | `54.69 dB` | `54.68 dB` | `54.29 dB` | **`54.01 dB`** | **Hypothesis holds** (`8×` cadence, flat lossless quality) |
| **`dynamic_light`** (whole) | `57.46 dB` | `55.77 dB` | `53.52 dB` | **`54.85 dB`** | **Hypothesis holds** (`54.9 dB` at `4%` budget) |
| **`pan_right`** (whole / lead) | `41.67 / 43.40 dB` | `37.37 / 37.55 dB` | `35.37 / 35.29 dB` | **`28.27 / 26.73 dB`** | **Falsified for `16×16` coupled tiles** (`-13.4 dB`) |
| **`full_motion_4d`** (whole / lead) | `42.45 / 45.65 dB` | `36.30 / 36.36 dB` | `34.51 / 34.32 dB` | **`28.33 / 26.22 dB`** | **Falsified for `16×16` coupled tiles** (`-14.1 dB`) |
| **`forward_foe`** (whole / center) | `31.35 / 48.79 dB` | `30.89 / 39.27 dB` | `26.84 / 34.25 dB` | **`26.04 / 27.99 dB`** | **Falsified** (`-20.8 dB` center FOE) |

### 9.2 Total GPU Utilization (`ms/sec`) & True Iso-GPU-Compute (`100%` `ray_bw` heavy load)

| Frequency | Fullscreen `100%` `ray_bw` (`ms/s`) | Iso-Shading 4D (`ms/s`, fixed / exec) | True Iso-GPU Budget (target `233 ms/s`) | True Iso-GPU Measured (`ms/s`) | True Iso-GPU 4D PSNR (whole / lead) | Live Real-Time Pacing (`0%` PBR) |
| :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| **`60 Hz`** | `432.2 ms/s` | `204.8 ms/s` (`23.3 / 181.5`) | `35%` (`1,260` tiles) | `208.1 ms/s` | **`42.55 / 45.69 dB`** | `60.0 FPS` (`1` miss) |
| **`120 Hz`** | `1,246.4 ms/s` (saturated!) | `233.3 ms/s` (`43.9 / 189.4`) | `16%` (`576` tiles) | `206.4 ms/s` | **`36.63 / 37.16 dB`** | `120.1 FPS` (`0` miss) |
| **`240 Hz`** | `1,759.4 ms/s` (impossible) | **`252.2 ms/s`** (`96.2 / 156.0`) | `6%` (`216` tiles) | `313.7 ms/s` | `30.73 / 28.69 dB` | `195.6 FPS` (`3` miss) |
| **`480 Hz`** | `4,089.6 ms/s` (impossible) | `518.4 ms/s` (`194.9 / 323.5`) | `1%` (`36` tiles) | `347.5 ms/s` | `26.28 / 25.26 dB` | **`485.2 FPS`** (`2.06 ms`) |

### 9.3 Four Measured Physical Walls Behind High-Hz Coupled-Tile Degradation

Causal ablation (`pan_right`, `60 → 480 Hz`) isolated **four distinct physical/architectural bottlenecks**:

1. **Sub-Tile Edge Quantization Amplification ($\Delta x < W_{\text{tile}}$):** When camera displacement per refresh drops below tile width (`16 px`), a `2 px` pan at `480 Hz` still invalidates the entire `16`-px-wide leading column (`45` tiles) and every vertical pillar edge on **every** refresh—scaling edge tile shading as $O(f)$ instead of $O(1)$ (`8×` amplification vs. `60 Hz`). **Causal proof:** switching from `16×16` to narrow `4×16` vertical strips (`4`-px wide, `576` strips at `4%` vs. `144` squares) recovered **`+3.86 dB` whole (`28.58 → 32.44 dB`) and `+5.27 dB` leading edge (`27.09 → 32.36 dB`)** at `480 Hz`, whereas `16x16h` (`28.23 dB`) did not because its admission cap still counted `16×16` macro-tiles.
2. **Linear Fixed-Pass Overhead ($f \cdot T_{\text{fixed}}$):** Full-resolution `Feeder + Queue + Present` (`~370–400 µs/refresh`) scales `8×` from `23.3 ms/s` (`60 Hz`) to `194.9 ms/s` (`480 Hz`), consuming `83.5%` of the entire `233 ms/s` iso-GPU compute budget before shading begins.
3. **GPU SM Wave-Tail Under-Occupancy Floor:** Below `~288` tiles/dispatch on a 6,144-core GPU, `Execute` stops scaling down linearly (`144` tiles at `480 Hz` took `674 µs` vs. `288` tiles at `240 Hz` in `650 µs`—a `2.07×` µs/tile penalty; `36` tiles at `1%` still consumed `178.1 ms/s`).
4. **Fixed-Frame Anchor Window Shrinkage ($16 / f$) & Hop Frequency ($O(f)$):** A 16-slice anchor ring spans `267 ms` at `60 Hz` (`+0.89 dB` gain) but shrinks to `33 ms` at `480 Hz` (`+0.35 dB` gain), increasing chained resampling frequency linearly with $f$.

### 9.4 Architectural Synthesis: Dual-Cadence Sweet Spot (`60–120 Hz` Paint + `240–480 Hz` Async Scanout)

The measurements prove that **high refresh rates help continuous rendering only when scanout frequency is decoupled from coupled screen-space tile-shading frequency** (or when shading moves to surface space with a hardware Visibility Buffer):
- **Coupled `240 Hz` (`8%` budget, `100%` `ray_bw`)** is already a major efficiency win over conventional rendering (`252.2 ms/s` vs. `1,759.4 ms/s` fullscreen — **`7.0×` less GPU** — with `34.5–35.4 dB` panning PSNR and `54.3 dB` localized-motion PSNR).
- **Going to `480 Hz` via Dual-Cadence Decoupling (Block 9)** — running `Feeder + Selective Tile Shading` at its SM-saturated, low-amplification sweet spot (**`60–120 Hz`, `16–32%` tiles, `36.6–45.7 dB`**) while running `HIGH`-priority **Async Scanout + Late Camera Warp at `480 Hz`** (`+360` extra warps/sec × `28 µs` ≈ **`+10.1 ms/s`**) — achieves `2.08 ms` `480 Hz` camera responsiveness at **`~243 ms/s` total GPU** (`2.1×` less GPU and `+10–14 dB` sharper than coupled `480 Hz` tile shading, and **`16.8×` less GPU** than impossible `480 Hz` fullscreen!).
- **Conditions required to unlock true `480 Hz` coupled shading:** (1) rasterized triangle Visibility Buffer (`Feeder < 60 µs`), (2) pixel/sub-tile-budget admission rather than macro-tile-count admission, (3) time-indexed (`ms`) anchor windows or surface-space shading caches, and (4) spatial-temporal work coalescing across SMs to avoid low-tile-count wave tails.

---

## 10. `v1.1.0` Microarchitectural Roadmap & Empirical Validation (Priorities 1–8)

In `v1.1.0`, all eight prioritized architectural upgrades and empirical validation harnesses were implemented across both the **Tactical Range** (Hardware Rasterized Visibility-Buffer 4D µarch) and **SDF Corridor** pipelines, followed by a multi-scenario visual artifact audit and fix pass on **NVIDIA RTX Spark N1X** (`1280×720`, `16×16` & `16x16h` tiles).

### 10.1 Implemented Microarchitectural Upgrades (Priorities 1–6)

1. **Priority 1 — Independent Per-Tile Publication (`per_tile_pub`)**: Added a persistent `80×45` `R32_UINT` per-tile publication directory (`tile_pub_dir_target_`) packing `(slot[2], pose_slot[6], epoch[16])` and a 64-entry `StructuredBuffer<AnchorPoseGpu>` shared with `present.hlsl`. `Feeder` publishes non-queued tiles, `QueueAdmit` publishes evicted tiles, and `Execute` atomically publishes each completed tile (after `DeviceMemoryBarrierWithGroupSync()` + 4-quadrant completion counter) directly into `tile_pub_dir_uav`. `present.hlsl` resolves each tile's own slot and exact camera pose for per-tile late-warp, eliminating frame-level paint completion barriers.
2. **Priority 2 — Pixel-Budget Admission (`pixel_budget`)**: `Feeder` accumulates exact per-bucket pixel demand (`countbits(sub_mask) * 16` for `16x16h` tiles, `tile_w * tile_h` otherwise) at `tile_indirect_args_uav` byte offsets `128..156`. `QueueAdmit` admits tiles strictly by priority bucket against the pixel budget (`offset 160..188` cursors), allowing sparse `16x16h` tiles to cover `1.6–2.5×` more macro-tiles within the exact same shading pixel budget.
3. **Priority 3 — Rasterized Visibility Buffer**: Carried forward from `v1.0.0` (`range_vs` + `range_vis_ps` → `range_feeder_score_cs`), running `1.54×–2.16×` faster than SDF ray-marched `Feeder` across `120–480 Hz`.
4. **Priority 4 — Sparse Authoritative Tile Storage**: Replaced the `16`-slice full-screen anchor `Texture2DArray` triplet (`185,532,416 B` = **`176.94 MiB`**) with a pooled `2048×1024` sparse tile atlas (`8,192` `16×16` slots = `24.0 MiB`) + `80×45×64` `R16_UINT` page table (`450 KiB`) + `64`-entry `AnchorPoseGpu` buffer (`5 KiB`) = **`25,626,624 B` (`24.44 MiB`)** — a **`7.24×` VRAM reduction** while expanding pose history `4×` deeper (`16 → 64`).
5. **Priority 5 — Time-Based Anchor Lifetimes (`time_anchor`)**: Upgraded `out_vis_uav` anchor slot tags to 6 bits (`0..63`) and replaced the fixed 16-frame expiry with a `0.25 s` wall-clock TTL (`anchor_time_params.y = 0.25`), preserving consistent real-time anchor lifetimes from `60 Hz` through `480 Hz`.
6. **Priority 6 — Persistent GPU Work Scheduler (`persistent_sched`)**: Added a persistent `192`-threadgroup work-stealing loop (`InterlockedAdd(196, 1)`) splitting each `16×16` tile into `4` independent `8×8` quadrants so low-tile-count dispatches (`<= 256` tiles at `480 Hz`) saturate GPU SMs cleanly.

### 10.2 Visual Artifact Scan & Fixes

A systematic 12-scenario visual and per-tile RMSE audit (`range` & `corridor`, idle/pan/FOE/ADS/rapid-fire/`16x16h`/`480 Hz`/live mid-slice `async_present`) uncovered and resolved four visual artifacts:
- **Viewmodel Stale Specular Patchwork (`range_tile_uarch.hlsl`)**: Cached moving/viewmodel tiles (`has_moving == true`, `has_uncached == false`) previously fell into Buckets 4–5 behind background refresh during camera pans, freezing old red ceiling reflections onto `16×16` pistol tiles next to fresh cyan reflections. Promoting `(has_moving && g_max_age_in_tile >= 2u)` to **Bucket 1** and `(has_moving)` to **Bucket 2** (plus cold-start trailing-corner repair for `g_uncached_count >= tile_area/2`) eliminated all stale pistol patches and cold-start grey corner tiles even at `480 Hz` / `4%` budget.
- **Silhouette 1-px Ringing & `16×16` Anchor Border Stepping (`tile_uarch.hlsl`, `range_tile_uarch.hlsl`)**: Expanded Catmull-Rom edge guards from `±1` to full `±2` axial + `±1` diagonal material/ID and depth checks, and replaced point-load edge/border fallbacks with page-table-aware 4-tap depth/ID-guarded bilinear interpolation (`sample_guarded_bilinear_anchor_atlas`, `sample_guarded_bilinear_prev`).
- **Foreground/Background Motion-Blur Bleed (`present.hlsl`)**: Switched `present.hlsl` depth fetches from linear filtering to exact point loads, excluded foreground viewmodel pixels (`depth <= 0.72`), and upgraded the 13-tap depth-bilateral blur to **min-slope plane-predicted depth rejection** (`expected_d = center_depth + depth_slope * t`, `smoothstep(0.032, 0.006, rel_d)`), cleanly separating objects only `40 cm` apart (`8.8 m` pillar vs. `9.2 m` sphere) while preserving smooth blur on oblique walls and floors.

### 10.3 Measured Benchmarks — Priority 7 (`480 Hz` Dual-Cadence & Ablations)

Measured on **NVIDIA RTX Spark N1X** (`1280×720`, `pan_right` unless noted; full raw JSON in `benchmarks/dual_cadence_480hz_v110.json`):

| Scene & Mode (`480 Hz`, `0%` stress) | Feeder (µs) | Execute (µs) | Total GPU (µs) | Eff. GPU (`ms/s`) | Shaded Tiles/f | `480 Hz` PSNR | Seam Excess |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **Range** Fullscreen `100%` | 141.0 | 442.6 | 617.6 | 296.4 | 3,600.0 | Ref | 0.0000 |
| **Range** Coupled `4%` `v1.0.0` baseline | 266.5 | 38.5 | 338.6 | 162.5 | 144.0 | 23.08 dB | +0.2008 |
| **Range** Coupled `4%` `16x16h` `v1.1.0` | 291.8 | 41.7 | 365.5 | 175.5 | 357.9 | **25.61 dB** (+2.53) | **+0.0505** (`4.0×` lower) |
| **Range** Dual-Cadence Async+PerTile (`18%`) | 299.8 | 98.8 | 499.3 | 239.6 (`478.8 Hz`) | 648.0 | — | — |
| **Corridor** Fullscreen `100%` | 269.3 | 585.7 | 888.1 | 426.3 | 3,600.0 | Ref | 0.0000 |
| **Corridor** Coupled `4%` `v1.0.0` baseline | 409.3 | 79.1 | 521.7 | 250.4 | 144.0 | 31.91 dB | +0.0393 |
| **Corridor** Coupled `4%` `16x16h` `v1.1.0` | 450.9 | 84.3 | 571.0 | 274.1 | 226.3 | **34.82 dB** (+2.91) | +0.0544 |
| **Corridor** Dual-Cadence Async+PerTile (`18%`) | 475.5 | 160.9 | 691.7 | 332.3 (`478.6 Hz`) | 612.7 | — | — |

**Direct Priority 1–6 A/B Ablations (`benchmarks/dual_cadence_480hz_v110.json`):**
- **Priority 1 (`per_tile_pub`, `220%` `ray_bw` overload, `full_motion_4d`, `35%` budget)**: Range held `119.7 Hz` scanout while lifting `paint_hz` **`42.6 → 60.1 Hz` (`+41.1%`)** with **`1,134`** mid-paint published tiles (`0` when OFF); Corridor held `120.5 Hz` scanout while lifting `paint_hz` **`21.8 → 30.0 Hz` (`+37.6%`)** with **`1,248`** mid-paint published tiles.
- **Priority 2 (`pixel_budget`, `480 Hz` `16x16h` `4%` Corridor `pan_right`)**: **`31.67 → 34.68 dB` (`+3.01 dB`)**, seam excess **`+0.0529 → +0.0382`**.
- **Priority 4 (Sparse Anchor Storage)**: **`185,532,416 B → 25,626,624 B`** (**`7.24×` VRAM reduction**).
- **Priority 5 (`time_anchor`, `480 Hz` `4%` Corridor `pan_right`)**: **`31.39 → 31.57 dB`**, seam excess **`+0.0404 → +0.0360`**.
- **Priority 6 (`persistent_sched`, `8×8` quadrant work-stealing)**: At low tile counts (`4% = 144` tiles), cut `Execute` **`83.8 → 53.3 µs` (`1.57×` faster, `-36.4%`)** on Corridor and **`36.9 → 33.1 µs` (`-10.3%`)** on Range. At `18%` (`648` tiles) where SMs are already saturated, Execute is parity on Range (`104.4 → 103.6 µs`) and `+9.1 µs` on Corridor (`150.8 → 159.9 µs`) due to work-stealing/completion atomics — confirming quadrant work-stealing is specifically advantageous in the low-tile-count high-refresh regime.

### 10.4 Measured Benchmarks — Priority 8 (Temporal Perceptual Quality Harness)

Measured over 12-frame deterministic `120 Hz` sequences (`18%` budget, `blur=off` for fidelity; `blur=on vs off` for contrast attenuation; raw JSON in `benchmarks/temporal_perceptual_v110.json`):

| Sequence (`18%` budget, `120 Hz`) | Spatial PSNR (mean / P5) | SSIM (mean / P5) | Temporal `tPSNR` / Flicker RMS | Seam Excess (mean / max) |
| --- | ---: | ---: | ---: | ---: |
| `corridor_slow_sphere` | 54.00 / 53.43 dB | 0.9997 / 0.9997 | 69.73 dB / 0.10 | -0.0002 / +0.0001 |
| `corridor_pan` | 68.32 / 41.63 dB | 0.9989 / 0.9886 | 65.61 dB / 0.30 | +0.0014 / +0.0095 |
| `range_pan` | 93.20 / 29.36 dB | 0.9904 / 0.8845 | 92.76 dB / 0.71 | +0.0051 / +0.0611 |
| `range_foe` | 43.86 / 25.30 dB | 0.9852 / 0.8753 | 92.41 dB / 1.09 | +0.0139 / +0.1489 |

*(Note: in paused single-step capture sequences, P5 captures the exact active-motion instant while mean reflects frames where background tiles have already settled; `range_idle` is bit-exact at `99.0 dB` / `max_err = 0`.)*

- **Asymmetric Leading-vs-Trailing Motion-Blur Contrast Attenuation (`coarse_blur=on` vs `off`, `pan_right`)**:
  - **Tactical Range**: trailing high-frequency contrast attenuated by **`49.1%`** (`2.31 → 1.18`), while the leading edge stays virtually untouched at **`1.4%`** (`3.75 → 3.69`).
  - **SDF Corridor**: trailing contrast attenuated by **`29.9%`** (`0.34 → 0.24`), while the leading edge stays virtually untouched at **`1.1%`** (`2.16 → 2.13`).

---

## 11. `v1.2.0` — Audit Hardening, `720p–4K` Scaling, Equal-Compute `2×2` VRS Comparison & Honest Measurement Methodology

All nine findings from the `v1.1.x` architectural audit plus the resolution-scaling, cancellation, scene-complexity, and equal-compute baseline roadmap were implemented and measured end-to-end on **NVIDIA RTX Spark N1X** (Windows 11 ARM64, D3D12 SM 6.0 `-WX`, MSVC 19.44 `/W4`). Full raw datasets are stored in `benchmarks/temporal_perceptual_v120.json` and `benchmarks/v120_audit_suite.json`.

### 11.1 Audit Issue Resolution Matrix

| Audit Item | Severity | `v1.2.0` Implementation & Measured Verification |
| --- | --- | --- |
| **Job-system lifetime race** | High | Moved `done_cv.notify_one()` inside `std::lock_guard<std::mutex> dl(done_mutex)` in `EngineJobSystem::parallel_for` (`src/job_system.cpp`), eliminating any window where stack-local `done_cv` could be destroyed before `notify_one()` returns. Verified `6/6` active-motion / async / heavy-scene / fire close cycles with `0` Windows Event Log crashes or hangs. |
| **Cross-queue tile publication consistency** | High | Replaced direct cross-queue `paint_queue_` UAV writes to `tile_pub_dir_target_` with **fence-gated staging commit**: compute writes into `tile_pub_staging_target_`, and `command_queue_` copies `tile_pub_staging_target_ → tile_pub_dir_target_` (`CopyResource` with full `COMMON ↔ COPY_SOURCE/COPY_DEST ↔ PIXEL_SHADER_RESOURCE` transitions) **only after** `paint_fence_->GetCompletedValue() >= inflight_paint_fence_value_`. Guarantees D3D12 cross-queue L2 flush and coherent tile reads without scanout stalls. |
| **Anchor pool eviction / aliasing** | High | Added `8,192`-entry `uint32` `anchor_pool_slot_gen_` (`32 KB` SRV+UAV) stamped with `cur_anchor_gen` once per tile when `Execute` claims a sparse pool slot, and checked in `Feeder` plus every cross-tile neighbor lookup in `sample_guarded_bilinear_anchor_atlas` / `range_guarded_bilinear_anchor_atlas`. Prevents stale sub-tile reuse (`16x16h`) after pool wraparound in `O(1)`. |
| **Continuous obsolete paint cancellation** | High | Between time-sliced async chunks (`paint_slice_active_`), `Renderer` cancels remaining slices whenever `discontinuity || dot(cam.fwd, inflight.fwd) < 0.92 || dist(cam.pos, inflight.pos) > 0.85 m || age > 0.10 s`, restores `tile_pub_staging_target_` from committed `tile_pub_dir_target_`, increments `cancelled_paint_jobs`, and starts a fresh paint immediately. Under `220%` `ray_bw` overload + 8 camera cuts: **`7` obsolete jobs cancelled**, scanout stayed locked at **`119.7 Hz`** (`252` reused presents, `1,347` mid-paint published tiles). |
| **Anchor pose retention at `480 Hz`** | Medium | Expanded `anchor_pose_count` from **`64 → 128`** (`128 / 480 Hz = 266.7 ms > 250 ms` full wall-clock TTL), packing 7-bit `anchor_slot` (`0..127`) into `vis` and `tile_pub_dir_target_` (`slot[2], pose_slot[7], epoch[23]`). Anchor VRAM at `720p` is **`24.91 MiB`** (`+0.47 MiB`, still **`7.10×`** smaller than `v1.0.0`'s `176.94 MiB`). Verified over `125` frames (`260.4 ms` at `480 Hz`) with zero wraparound (`28.55 dB`, `0.8499` SSIM). |
| **Feeder overhead (`GatherRed`)** | High | Replaced the `24` individual per-pixel `Load` edge-guard instructions in both `Feeder` shaders with **`4`–`8` hardware `GatherRed` `2×2` gathers** covering the exact `4×4` Catmull-Rom footprint (with short-circuiting depth gathers when material/ID edges trigger). Measured `720p` `pan_right` Feeder time dropped **`273 → 237–250 µs` (`-8.4%` to `-13.2%`)** on Range and **`445 → 332–347 µs` (`-22.0%` to `-25.4%`)** on Corridor. |
| **Temporal benchmark methodology** | High | Added `RenderFrameConfig::freeze_cache_update` (paused non-stepping frames skip `Feeder`/`QueueAdmit`/`Execute` completely and re-present `last_presented_slot_`) plus atomic `step_capture <pid> <steps> <tag>` CLI. Eliminated all silent paused-frame settling — immediately surfacing and leading us to fix a dark metallic fallback artifact at `480 Hz` / `5%` budget (`+6.35 dB` gain on `range_480hz_pan`, `19.75 → 26.10 dB`, `3.4×` lower seam excess). |
| **Scene complexity (`255` instances)** | High | Expanded `max_range_instances` from `64 → 384` (9-bit `inst_encoded` in `vis_word`, guaranteed non-zero `id_tag = 1 + (inst_idx % 63)`) and added `set <pid> scene_density standard|heavy` spawning **`255` live instanced renderables** (`31 + 224` tiered steel targets, `56` oscillating dynamically with exact motion vectors). |
| **Physical display latency** | Outstanding | **Honest boundary**: software pacing timestamps (`119.7 Hz` / `478.8 Hz`) measure application-to-`Present` cadence only — **not** physical input-to-photon display latency. Measuring real glass-to-photon latency requires external hardware instrumentation (photodiode / NVIDIA LDAT / Reflex Latency Analyzer / `1000+` FPS high-speed camera) and a physical `240/480 Hz` panel, which are not attached to this ARM64 host. |

### 11.2 Honest Zero-Settling Temporal Perceptual Quality (`benchmarks/temporal_perceptual_v120.json`)

Measured with atomic `step_capture` + `freeze_cache_update` (`12` consecutive active frames at `120 Hz`, `18%` budget, `0` background settling frames):

| Sequence (`1280×720`, `18%` budget, `blur=off`) | Mean PSNR | P5 PSNR | Mean SSIM | P5 SSIM | Temporal `tPSNR` | Flicker RMS | Mean Seam Excess |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `range_pan_18pct_blur_off` | `29.02 dB` | `28.51 dB` | `0.8854` | `0.8787` | `28.43 dB` | `9.67` | `+0.0529` |
| `range_foe_18pct_blur_off` | `40.67 dB` | `25.21 dB` | `0.9744` | `0.8792` | `75.57 dB` | `1.99` | `+0.0197` |
| `corridor_pan_18pct_blur_off` | `37.77 dB` | `37.28 dB` | `0.9853` | `0.9836` | `40.63 dB` | `2.39` | `+0.0146` |
| `corridor_slow_sphere_18pct` | `53.73 dB` | `53.24 dB` | `0.9997` | `0.9997` | `69.73 dB` | `0.10` | `-0.0006` |

- **True Cold-Start / Discontinuity Recovery Curves (`18%` budget, zero hidden settling)**:
  - **`range_manual`**: `t+1 = 18.32 dB` (`0.8108` SSIM) → `t+2 = 21.29 dB` (`0.8801`) → `t+4 = 28.31 dB` (`0.9661`) → **`t+6 = 99.00 dB` (`1.0000` bit-exact)** (matching `⌈100% / 18%⌉ = 6` refreshes exactly).
  - **`corridor_slow_object`**: `t+1 = 22.36 dB` (`0.8783`) → `t+2 = 23.06 dB` (`0.9060`) → `t+4 = 29.55 dB` (`0.9790`) → **`t+6 = 54.53 dB` (`0.9997` SSIM)**.
- **Directional Motion-Blur Contrast Split (`blur=on` vs. `blur=off`)**:
  - **Tactical Range**: trailing HF attenuated **`49.5%`** (`2.32 → 1.17`), leading HF only **`2.1%`** (`3.73 → 3.65`).
  - **SDF Corridor**: trailing HF attenuated **`29.8%`** (`0.35 → 0.24`), leading HF untouched (**`-0.8%`**, `2.14 → 2.15`).

### 11.3 Resolution Scaling (`720p` through `4K` — `benchmarks/v120_audit_suite.json`)

Measured live on **NVIDIA RTX Spark N1X** (`pan_right`, `120 Hz`, `16×16` tiles, `0%` synthetic load, `100%` fullscreen vs. `18%` 4D selective shading):

| Scene & Resolution | Pixels | Full `100%` Total / Exec (`µs`) | 4D `18%` Total / Exec (`µs`) | 4D `18%` Feeder (`µs`) | Execute Speedup | Total GPU Speedup | Anchor VRAM | Dir SRAM |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **Range `720p`** (`1280×720`) | `0.92M` | `605` / `445` | **`381`** / **`100`** | `250` | **`4.45×`** | **`1.59×`** | `24.91 MiB` | `84.4 KB` |
| **Range `1080p`** (`1920×1080`) | `2.07M` | `1,421` / `1,052` | **`830`** / **`208`** | `545` | **`5.06×`** | **`1.71×`** | `26.02 MiB` | `191.2 KB` |
| **Range `1440p`** (`2560×1440`) | `3.69M` | `2,655` / `1,944` | **`1,530`** / **`396`** | `973` | **`4.91×`** | **`1.74×`** | `27.55 MiB` | `337.5 KB` |
| **Range `4K`** (`3840×2160`) | `8.29M` | `6,314` / `3,913` | **`3,515`** / **`768`** | `2,397` | **`5.10×`** | **`1.80×`** | `31.94 MiB` | `759.4 KB` |
| **Corridor `720p`** (`1280×720`) | `0.92M` | `964` / `664` | **`510`** / **`130`** | `347` | **`5.11×`** | **`1.89×`** | `24.91 MiB` | `84.4 KB` |
| **Corridor `1080p`** (`1920×1080`) | `2.07M` | `2,437` / `1,502` | **`1,165`** / **`340`** | `745` | **`4.42×`** | **`2.09×`** | `26.02 MiB` | `191.2 KB` |
| **Corridor `1440p`** (`2560×1440`) | `3.69M` | `3,996` / `2,102` | **`2,448`** / **`479`** | `1,515` | **`4.39×`** | **`1.63×`** | `27.55 MiB` | `337.5 KB` |
| **Corridor `4K`** (`3840×2160`) | `8.29M` | `12,182` / `6,594` | **`5,758`** / **`1,192`** | `3,481` | **`5.53×`** | **`2.12×`** | `31.94 MiB` | `759.4 KB` |

**Key scaling takeaway**:
- **Execute scales linearly at `4.4×–5.5×` speedup all the way to native `4K`**, cutting `4K` Corridor from `12.18 ms` (missing `120 Hz`) down to **`5.76 ms`** (locked `120 Hz`), and `4K` Range down to **`3.52 ms`** (**`284 FPS` GPU headroom**) with only **`31.94 MiB`** sparse anchor VRAM across `128` poses!
- **Feeder remains the scaling limiter** at `4K` (`68%` of Range `18%` total GPU time, `60%` of Corridor) — reinforcing that moving visibility classification to coarse-to-fine / hardware-assisted tile culling or lower-rate reprojection checks is the highest-leverage next step for `4K` + lightweight shaders.

### 11.4 Equal-Compute `2×2` VRS / Half-Res Baseline (`25%` Shaded Pixels) vs. `18%` 4D Selective Shading

Implemented `set <pid> half_res_baseline on|off` shading 1 pixel per `2×2` quad (`25%` of pixels across `100%` of tiles) through the exact same VisBuffer/PBR shaders, compared against `<= 18%` 4D selective shading using zero-settling `step_capture` (`6` frames each at `1280×720`):

| Scenario | `2×2` VRS (`25%` px) PSNR / SSIM | `2×2` VRS GPU Total / Exec (`µs`) | 4D Selective (`<=18%` px) PSNR / SSIM | 4D Selective GPU Total / Exec (`µs`) | 4D Quality Advantage | 4D GPU Speedup vs. VRS |
| --- | --- | --- | --- | --- | --- | --- |
| `range_pan` | `25.21 dB` / `0.8344` | `552` / `387` (`25.0%` px) | **`29.05 dB` / `0.8853`** | **`398`** / **`103`** (`18.0%` px) | **`+3.85 dB` / `+0.0510`** | **`1.39×`** (`3.76×` Exec) |
| `range_foe` | `26.52 dB` / `0.8481` | `558` / `400` (`25.0%` px) | **`43.79 dB` / `0.9951`** | **`215`** / **`31`** (`3.4%` px) | **`+17.27 dB` / `+0.1470`** | **`2.60×`** (`12.9×` Exec) |
| `corridor_pan` | `33.26 dB` / `0.9526` | `981` / `674` (`25.0%` px) | **`37.89 dB` / `0.9854`** | **`552`** / **`152`** (`18.0%` px) | **`+4.63 dB` / `+0.0328`** | **`1.78×`** (`4.43×` Exec) |
| `corridor_slow` | `32.44 dB` / `0.9333` | `1,033` / `690` (`25.0%` px) | **`52.09 dB` / `0.9997`** | **`404`** / **`85`** (`10.9%` px) | **`+19.64 dB` / `+0.0663`** | **`2.56×`** (`8.12×` Exec) |

**Result**: Across every scenario — even aggressive continuous panning — `18%` 4D selective shading **beats `25%` `2×2` VRS simultaneously in both perceptual quality (`+3.85` to `+19.64 dB` PSNR, `+0.033` to `+0.147` SSIM) AND GPU execution cost (`1.39×` to `2.60×` faster total GPU, `3.76×` to `12.9×` faster Execute)**. Uniform `2×2` spatial decimation permanently blurs static and leading-edge detail while still shading `25%` of pixels across every tile (including unchanged areas and wave-divergent quads), whereas 4D selective shading concentrates full `1×1` sharpness into coherent tiles where temporal error actually occurs.

### 11.5 Scene Complexity Scaling (`31` vs. `255` Instances)

| Tactical Range Complexity (`720p`, `pan_right`, `120 Hz`) | Renderables | Full `100%` Total / Feeder / Exec (`µs`) | 4D `18%` Total / Feeder / Exec (`µs`) | Execute Speedup | Total Speedup | Zero-Settling PSNR / SSIM |
| --- | --- | --- | --- | --- | --- | --- |
| `standard` | `31` | `649` / `140` / `480` | **`389`** / `249` / **`107`** | **`4.49×`** | **`1.67×`** | `29.33 dB` / `0.8810` |
| `heavy` (`+224` tiered targets, `56` animated) | `255` (`8.2×`) | `654` / `142` / `480` | **`406`** / `268` / **`105`** | **`4.57×`** | **`1.61×`** | `23.78 dB` / `0.8547` |

- Hardware VisBuffer rasterization + 4D Execute time stays nearly constant across an **`8.2×` instance count jump** (`389 → 406 µs`, `+17 µs`). However, heavy dynamic-object density (`56` continuously oscillating foreground targets + dense parallax disocclusion) reduces cache hit rate (`36.3% → 27.3%`) and lowers `18%`-budget PSNR (`29.33 → 23.78 dB`), clearly quantifying how dense moving-instance parallax increases minimum refresh bandwidth demand.

### 11.6 Hardware Performance Counters & Remaining Physical-Rig Items

- **Hardware Performance Counters**: `ncu` (`NVIDIA Nsight Compute 2026.4.0.0`) is installed on this host, **but `ncu` profiles CUDA kernels only — not Direct3D 12 compute/graphics queues**. Neither `ngfx` (NVIDIA Nsight Graphics CLI) nor `pixtool` (Microsoft PIX CLI) is installed on this Windows 11 ARM64 host. Therefore, SM warp occupancy, L1/L2 cache hit rates, and DRAM traffic bytes per tile remain unmeasured in `v1.2.0` and require installing Nsight Graphics or PIX for Windows; all GPU timings reported in this document come from verified D3D12 hardware timestamp queries (`ID3D12QueryHeap`).
- **Remaining Future Roadmap**: (1) Install Nsight Graphics / PIX for D3D12 SM occupancy, L2 hit rate, and DRAM bandwidth counters; (2) add TAAU temporal upscaling comparison alongside the `2×2` VRS baseline; (3) split diffuse/specular/shadow independent lighting layers for finer invalidation; (4) measure real glass-to-photon latency on a physical `240/480 Hz` display with LDAT / Reflex Latency Analyzer.
