# Experiment plan: display-clock continuous rendering

## Objective and priorities

Test whether a **display-driven, persistent temporal rendering architecture**—using **velocity-adaptive coarse averaging on large moves**, **leading-edge + cache-lifetime motion prioritization**, **deceleration pre-warming**, and **decoupled update frequencies**—delivers measurably better pacing, latency, and perceptual quality per unit GPU compute & memory bandwidth than conventional frame-based rendering and modern equal-compute baselines.

Optimize and report strictly in this order:
1. **Display pacing:** hit every refresh deadline at the target monitor's verified upper refresh bound (`120 / 240 / 480 Hz` where supported) with zero stalls or mosaic voids.
2. **Input-to-visual latency:** keep camera and interactive target response tightly coupled to the display deadline, independent of heavy shading cost.
3. **Perceptual convergence & image quality:** stay crisp during stationary and smooth-pursuit motion, degrade smoothly into coherent coarse blur only during above-pursuit high-velocity moves or cuts, and converge back to full sharpness faster than human detection (~20–30 ms).

Every experiment below is designed to **falsify** a specific assumption before building the next layer. If a mechanism fails its passing criterion (for example, if screen-space persistence loses to surface-space caching or bandwidth overhead exceeds ALU savings), record the failure honestly and pivot the architecture rather than hiding the regression.

---

## Target architecture to build and evaluate

```
[Display Clock (120–480 Hz Master Deadline)]
        │
        ▼
[1. Late Pose + Velocity / Acceleration Estimator]
    - Computes angular velocity (ω), angular acceleration (dω/dt),
      linear translation (v), and Focus of Expansion (FoE)
        │
        ▼
[2. Persistent State Reprojection & Authoritative Firewall]
    - Compares Screen-Space Anchor-Pose Cache vs. Surface-Space Atlas + VisBuffer
    - Tracks per-pixel provenance age (0..254 valid, 255 unshaded/coarse)
    - Never feeds synthesized/blurred display output back into authoritative cache
        │
        ▼
[3. Leading-Edge + Velocity-Adaptive Tile Scheduler]
    - Computes Priority = VisualError * ShiftedGazeWeight(ω) * ExpectedLifetime(v) / Cost
    - High velocity / cut -> 100% screen coverage at coarse tier (4×4 / 2×2 + directional avg)
    - Decelerating -> pre-warm leading edge + destination gaze zone to 1×1
    - Small moves / still -> funnel 100% compute into changed tiles & dynamic layers
        │
        ▼
[4. Independent Multi-Frequency Shading & Lighting Layers]
    - Visibility / transforms @ display rate
    - Dynamic / view-dependent specular @ high rate
    - Diffuse / GI / shadows / reflections @ amortized rates (tested for phase lag)
        │
        ▼
[5. Dedicated High-Priority Presentation & Late UI Compositor]
    - Consumes latest coherent versioned buffers; never blocked by shading backlog
```

---

## Falsification-first experiment sequence

| Phase | Experiment | Core Question to Answer | Passing / Falsification Criterion |
| :---: | :--- | :--- | :--- |
| **E0** | **Baseline harness, display clock & CLI** | Can we run deterministic Continuity Lab paths, exact-timestamp Ground Truth captures, GPU timestamps, and full JSON CLI inspection with zero stalls? | Locked deadline pacing (`0` misses at baseline), reproducible `.ppm` captures at exact virtual timestamps, full `continuous_render_cli` CRUD/trace control. |
| **E1** | **Velocity-adaptive coarse-to-fine fallback ("blur on large moves")** | Does switching to full-screen `4×4` / `2×2` coarse average + directional motion blur above velocity threshold $V_{\text{coarse}}$ eliminate camera-cut voids and whip-pan mosaics? | Zero black/void pixels on 100% cuts and 600°/sec whips; smooth full-screen image in 1 refresh; convergence back to `>= 36 dB` / `>= 98%` edge sharpness within `<= 25 ms` at 240 Hz. |
| **E2** | **Leading-edge priority + Expected Screen Lifetime + Deceleration pre-warming** | Does prioritizing `ShiftedGazeWeight(ω) × ExpectedLifetime(v)` + trailing-edge starvation + deceleration pre-warming beat uniform and static-foveal schedulers at the exact same tile budget? | Measurably higher PSNR/SSIM in the **post-turn landing zone** at `Stop+0 ms` and `Stop+8 ms`, higher average cache reuse per shaded tile (cache-hit lifetime), and zero visible trailing-edge distraction. |
| **E3** | **Smooth-pursuit vs. whip-pan perceptual calibration** | Where is the exact velocity threshold where coarse averaging turns from "natural motion blur" into objectionable "TAA vaseline" when tracking a moving object or strafing? | Empirically mapped curve across `10, 20, 40, 80, 180, 400 °/sec` (both scripted metrics and blinded human A/B viewing); moving smooth-pursuit targets stay sharp while above-pursuit whips degrade cleanly. |
| **E4** | **Small-move resampling audit: Chained warp vs. Anchor-pose vs. Surface-space cache** | Does persistent screen-space caching survive subtle mouse drift (`0.5–3 px/refresh`) without progressive blur, or does surface-space caching + high-Hz Visibility Buffer win outright? | Side-by-side sharpness retention (`%` edge contrast after 60 frames of slow drift), memory footprint (MB), and GPU pass time across all three caching structures. |
| **E5** | **Tile granularity & guard-band overhead sweep (`8×8`, `16×16`, `32×32`)** | How much real-world invalidation amplification occurs along strafing silhouettes, and do tile boundaries remain invisible without +26–56% guard-band bloat? | Measured dirty-tile % vs. dirty-pixel % across `8×8`, `16×16`, `32×32`; boundary seam metric (`dB` delta at tile edges vs. interiors) with and without guard bands. |
| **E6** | **Decoupled multi-frequency layers (diffuse vs. specular vs. shadows)** | When shadows/GI update at `15–30 Hz` and geometry/specular at `120–240 Hz`, at what cadence mismatch does temporal phase detachment become visible? | Quantified GPU time saved vs. shadow-detachment pixel lag and specular error under camera translation and moving light sources. |
| **E7** | **Memory bandwidth & 1%-low stress audit** | Does persistent tile state actually reduce **memory bandwidth** (not just shader ALU), or does full-screen cache read/warp/write at 240 Hz bottleneck power-constrained GPUs? | Measured GPU counters / bandwidth proxies (bytes read+written per displayed frame) and `p99` / worst-case frame times at `720p`, `1080p`, `1440p`, and `4K` across `stress = 0..64`. |
| **E8** | **Equal-compute shootout against modern incumbents** | At the exact same millisecond GPU budget and display refresh, does Continuous Render Lab beat real modern baselines? | Head-to-head PSNR, SSIM, FovVideoVDP, convergence ms, and input-to-present latency vs.: **(A)** Native full render, **(B)** `50–67%` resolution + Temporal Upscaling + VRS + Late Frame Warp, and **(C)** Surface-space shading cache + High-Hz Visibility Buffer. |
| **E9** | **Microarchitectural requirements ledger** | Only *after* E1–E8 pass in software: which bottlenecks genuinely require fixed-function hardware vs. what standard D3D12 compute/work-graphs already solve? | Data-backed hardware feasibility report citing actual measured dispatch overhead, working-set MB, SIMT wave occupancy, and bandwidth budgets—no speculative speedup calculators. |

---

## Open design decisions to refine before coding Phase E0/E1

Before writing the core D3D12 pipeline, align on these concrete design choices:

1. **First scene geometry representation:**
   - **Option A (Fastest to E1–E3):** Procedural raymarched/analytic D3D12 scene (like `Frame Warp Lab`'s Motion Lab) so we can test leading-edge priority, velocity coarse-blur, and deceleration pre-warming within days.
   - **Option B (Needed for E4 surface-space caching):** True rasterized triangle meshes with UV coordinates and a packed `R32_UINT` Visibility Buffer (`triangle_id + barycentrics`), enabling direct head-to-head testing of screen-space persistent tiles vs. texture/surface-space caches from day one.
   - *Recommendation:* Start with a lightweight **rasterized mesh Continuity Lab** (simple procedural boxes, pillars, textured corridors, moving spheres/vehicles generated on CPU into static/dynamic vertex+index buffers with clean UVs) so we get Visibility Buffer + Surface-Space Cache compatibility immediately without complex asset loaders!
2. **Coarse-mode blur style during high velocity:**
   - **Option A:** `4×4` spatial coarse shading + directional velocity blur filter (closest to camera shutter / retinal integration).
   - **Option B:** `4×4` coarse shading with sharp material-ID edges (no artificial blur, just lower spatial frequency until stabilized).
   - *Recommendation:* Implement both as selectable `coarse_style` CLI modes (`block_coarse` vs. `directional_blur`) so we can A/B test which feels more natural to human vision!
3. **Target display refresh rates to optimize for:**
   - Local desktop display is nominal `120 Hz` (with virtual/offscreen pacing tests up to `240 Hz` and `480 Hz` to measure the perceptual convergence threshold where 4–5 refresh convergence drops below `25 ms`).
4. **Code reuse vs. clean-slate build from `Frame Warp Lab`:**
   - Should we port `Frame Warp Lab`'s proven low-latency infrastructure (DWM deadline pacer, Raw Input, PCL ETW instrumentation, shared-memory CLI IPC) cleanly into `Continuous Render Lab` so we skip boilerplate and jump straight into E1–E4, or build fresh minimal versions?
