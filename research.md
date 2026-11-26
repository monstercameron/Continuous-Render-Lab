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

## 4. Five hard engineering constraints to confront head-on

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
   - Scanout-aware beam-racing introduces rolling-shutter skew on fast horizontal pans and is blocked on standard Windows 11 WDDM `FLIP_DISCARD` swap chains + buffering monitor TCONs (treat scanout racing as an analytical/XR-only reference tier, not a Windows desktop claim).

---

## 5. Carry-over empirical baselines from Frame Warp Lab (`v0.19.0–v0.24.0`)

On the local target machine (**Windows 11 ARM64, NVIDIA RTX Spark N1X**), `Frame Warp Lab` already established several critical ground truths that inform this lab:
- **PAR selective tile compute works at heavy shader loads, but has a crossover floor:** At `1080p` `stress=32–64`, `15%` PAR beat `67%` spatial upscaling (`+2.29 dB`) and VRS Tier 2 (`+3.38 dB`) at `5–7×` faster GPU time (`4K` `stress=64` reached `4.82×` standalone and `12.24×` stacked with zero-alloc DRS). However, at `stress=0` (cheap shaders), fixed full-res visibility + 3-pass dispatch overhead made PAR `1.5–2.9×` *slower* than native rendering.
- **Unshaded provenance (`age = 255`) + `4×4` coarse fallback is mandatory:** Without an explicit unshaded sentinel and coarse fallback, `5%` budgets and `100%` camera cuts suffered massive dark voids (`15.18 dB` on `Cut+0`); adding `4×4` coarse-to-fine lifted `Cut+0` to `28.95 dB` and converged to `39.18 dB` in `25 ms` at 240 Hz.
- **Zero-allocation sub-rect backing survives resolution shifts:** Per-frame DRS inside fixed backing textures ran `0` reallocations and preserved temporal caches across scale changes.

Continuous Render Lab starts from those hard-won lessons and pushes into the **next architectural questions**: leading-edge + expected-lifetime scheduling, velocity-adaptive coarse blur vs. smooth pursuit, deceleration pre-warming, screen-space vs. surface-space persistence, decoupled lighting frequencies, and bandwidth-honest equal-compute comparisons.

---

## 6. Relevant literature and architectural precedent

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
