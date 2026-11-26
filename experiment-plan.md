# Experiment plan: display-clock continuous rendering

## Objective and priorities

Test whether a **display-driven, persistent temporal rendering architecture**—using **velocity-adaptive coarse averaging on large moves**, **leading-edge + cache-lifetime motion prioritization**, **deceleration pre-warming**, and **decoupled update frequencies**—delivers measurably better pacing, latency, and perceptual quality per unit GPU compute & memory bandwidth than conventional frame-based rendering and modern equal-compute baselines.

Optimize and report strictly in this order:
1. **Display pacing:** hit every refresh deadline at the target monitor's verified upper refresh bound (`120 / 240 / 480 Hz` where supported) with zero stalls or mosaic voids.
2. **Input-to-visual latency:** keep camera and interactive target response tightly coupled to the display deadline, independent of heavy shading cost.
3. **Perceptual convergence & image quality:** stay crisp during stationary and smooth-pursuit motion, degrade smoothly into coherent coarse blur only during above-pursuit high-velocity moves or cuts, and converge back to full sharpness faster than human detection (~20–30 ms).

Every experiment below is designed to **falsify** a specific assumption before building the next layer. If a mechanism fails its passing criterion (for example, if screen-space persistence loses to surface-space caching or bandwidth overhead exceeds ALU savings), record the failure honestly and pivot the architecture rather than hiding the regression.

---

## Target Tile µarch Pipeline (9 Explicit Hardware-Emulated Blocks)

Each microarchitectural block is implemented as an isolated D3D12 SM 6.0 GPU pass / structured buffer with its own GPU timestamp and hardware-style CLI counters:

```
[Display Master Clock (120–480 Hz Deadline)]
        │
        ├──► [9. Reserved Warp & Scanout Lane (HIGH-priority queue, reads committed versions only)]
        ▼
[1. Front-End Visibility & Invalidation Feeder]
    - Pose/velocity/acceleration (ω, dω/dt, v, FoE) + fast visibility + anchor-pose reprojection
        │
        ▼
[2. On-Chip Tile State Directory (Metadata SRAM ~130–260 KB @ 1080p)]
    - Per-tile: tier, age(0..255), anchor_pose_id, geo/light rev, dirty_subtile_mask, published_version
        │
        ▼
[3. Prioritization Engine]
    - Priority = VisualError × ShiftedGazeWeight(ω) × ExpectedScreenLifetime(v) / Cost
        │
        ▼
[4. Priority-Bucketed Queue & Deadline Evictor (8–16 GPU Histogram Bins)]
    - Wave-compacted admission; overflow bins dropped cleanly at deadline (zero backlog)
        │
        ▼
[5. Job Coalescer & Morton Spatial Batcher]
    - Groups admitted jobs by JobType (zero SIMD divergence) + Morton Z-order (L1/L2 locality)
        │
        ▼
[6. Typed Job Execution Units] ◄── [7. Closed-Loop Budget Governor & Deadline Watchdog]
    - COARSE_4X4_AVG / REFINE_2X2 / REFINE_1X1 / SPECULAR_VIEW / LIGHT_SHADOW_UPDATE
        │
        ▼
[8. Atomic Tile Version Controller & Authoritative History Firewall]
    - Double-buffered tile commit (zero half-painted tearing); blurs/warps never poison cache
```

---

## Tile-µarch-first experiment sequence (falsification-gated)

| Phase | Experiment | Core Question to Answer | Passing / Falsification Criterion |
| :---: | :--- | :--- | :--- |
| **E0** | **Tile µarch foundation: Display Clock, Directory SRAM, Feeder & CLI (`v0.2.0`)** | Can we run the deterministic Continuity Lab scene, maintain the Tile State Directory, capture exact-timestamp Ground Truth, and emit full µarch JSON telemetry? | Locked deadline pacing (`0` misses at baseline), reproducible `.ppm` captures, full `continuous_render_cli` telemetry (queue depth, tile age histogram, GPU pass µs). |
| **E1** | **Job System, Prioritization Engine, Bucketed Queue & Coalescer (`v0.3.0`)** | Does our 8-bin GPU priority queue + `JobType`/Morton coalescer + Leading-Edge (`ShiftedGaze × ExpectedLifetime`) + Deceleration Pre-Warming scheduler beat FIFO and static-foveal schedulers at identical job budgets? | Higher PSNR/SSIM in the **post-turn landing zone** at `Stop+0 ms` and `Stop+8 ms`, higher **average cache lifetime per shaded tile** (leading-edge ROI), `< 150 µs` total queue+coalescer overhead at 1080p, and measurable GPU µs win from Morton/type coalescing vs. uncoalesced dispatch. |
| **E2** | **Tile Size & Shape µarch Sweep (`v0.4.0`)** | What is the optimal tile size and shape for a display-driven leading-edge GPU: `8×8`, `16×16`, `32×32`, vertical strips (`4×16`, `8×16`), horizontal strips (`16×4`, `16×8`), eccentricity quadtree, or **Hierarchical `16×16` + `4×4` sub-tile dirty bitmask**? | Ranked scorecard across all 6 µarch metrics: invalidation amplification ratio (`shaded_px / dirty_px`), directory SRAM KB, scheduler µs, execution µs per 1K shaded pixels, DRAM sector bandwidth proxy, and tile-boundary seam dB. |
| **E3** | **Typed Jobs, Atomic Versioning, Budget Governor & Velocity Coarse Blur (`v0.5.0`)** | Does switching to full-screen `COARSE_4X4_AVG` / directional blur above $V_{\text{coarse}}$ via the closed-loop Budget Governor eliminate camera-cut voids, whip-pan mosaics, and intra-tile tearing? | Zero black voids or half-painted tile tearing on 100% cuts and 600°/sec whips; `0` deadline misses under stress spikes; convergence to `>= 36 dB` / `>= 98%` sharpness in `<= 25 ms` at 240 Hz. |
| **E4** | **Smooth-pursuit vs. whip-pan perceptual calibration** | Where is the exact velocity threshold where coarse averaging turns from "natural retinal blur" into objectionable "TAA vaseline" during smooth pursuit? | Mapped curve across `10, 20, 40, 80, 180, 400 °/sec` (automated + blinded human A/B); tracked smooth-pursuit targets stay crisp while above-pursuit whips degrade cleanly. |
| **E5** | **Small-move resampling audit: Chained warp vs. Anchor-pose vs. Surface-space cache** | Does persistent screen-space caching survive subtle drift (`0.5–3 px/refresh`) without progressive blur, or does a Surface-Space Atlas + High-Hz Visibility Buffer win? | Side-by-side edge sharpness retention after 60 drift frames, VRAM footprint (MB), and GPU pass time across all three caching structures. |
| **E6** | **Decoupled multi-frequency layers (diffuse vs. specular vs. shadows)** | When shadows/GI run at `15–30 Hz` and visibility/specular at `120–240 Hz`, at what cadence mismatch does temporal phase detachment become visible? | Quantified GPU time saved vs. shadow-detachment pixel lag and glossy reflection error under translation and moving lights. |
| **E7** | **Memory bandwidth & 1%-low stress audit** | Does the Tile µarch actually reduce **memory bandwidth** (not just shader ALU), or does persistent cache traffic at 240 Hz bottleneck power-constrained GPUs? | Measured DRAM bandwidth proxies (bytes read+written per displayed frame) and `p99` / worst-case frame times at `720p`, `1080p`, `1440p`, and `4K` across `stress = 0..64`. |
| **E8** | **Equal-compute shootout against modern incumbents** | At the exact same GPU millisecond budget and display refresh, does our winning Tile µarch beat modern production baselines? | Head-to-head PSNR, SSIM, FovVideoVDP, convergence ms, and input-to-present latency vs.: **(A)** Native full render, **(B)** `50–67%` resolution + Temporal Upscaling + VRS + Late Warp, and **(C)** Surface-Space Cache + High-Hz Visibility Buffer. |
| **E9** | **Silicon & hardware feasibility ledger** | Only *after* E1–E8 pass in software: which Tile µarch blocks truly merit fixed-function silicon vs. what standard D3D12 compute/Work Graphs already solve? | Data-backed microarchitecture report citing measured SRAM footprint, queue dispatch µs, wave occupancy, and bandwidth budgets—no unverified speedup calculators. |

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
