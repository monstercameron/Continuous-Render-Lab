# Test scene design: The Continuity Lab

The Continuity Lab is a deterministic, repeatable obstacle course engineered specifically to **validate and try to break** continuous, velocity-adaptive, leading-edge-prioritized rendering. Unlike a general benchmark, every station isolates one concrete perceptual or architectural hypothesis.

## Geometry & asset baseline

Use clean, CPU-generated rasterized triangle meshes (with explicit UVs, normals, roughness, and material IDs) so the exact same scene supports:
- Conventional forward/deferred rendering (ground truth reference)
- Screen-space persistent tile caching (anchor-pose and chained warp)
- Visibility Buffer + surface/texture-space shading caches (Phase E4)
- Controllable per-pixel shading complexity (`stress` 0..64) to simulate heavy PBR/lighting shaders without asset bloat.

## Stations & deterministic camera paths

| Station / Path | Motion Profile | What It Tests | Failure Mode It Exposes |
| :--- | :--- | :--- | :--- |
| **1. Micro-drift wall (`micro_drift`)** | Very slow aim/pan (`0.5–3 px/refresh`) over fine text, brick seams, and high-frequency grids. | Persistence on small moves. | Chained-warp bilinear resampling blur ("gradual melting" of static textures). |
| **2. Leading-edge turn corridor (`turn_sweep`)** | Accelerated turn (`0 → 180°/sec → 0`) down a numbered corridor with landmarks on the incoming wall. | Leading-edge priority, trailing-edge starvation, and **deceleration pre-warming**. | Blurry "pop-into-focus" lag right when the camera stops if the landing zone wasn't pre-warmed. |
| **3. Smooth-pursuit track (`smooth_pursuit`)** | Moderate camera pan (`15–30°/sec`) tracking a detailed moving target across a textured background + foreground pillars. | The **smooth-pursuit vision trap**. | Turning the tracked target into "TAA vaseline" when coarsening triggers too early on moderate speed. |
| **4. Forward FoE tunnel (`forward_foe`)** | High-speed forward travel through a ringed tunnel with fine center targets and peripheral markers. | Focus-of-Expansion priority + peripheral coarse falloff. | Wasted compute on fast-exiting outer borders vs. sharp vanishing point. |
| **5. Static-camera dynamic lighting (`dynamic_light`)** | Completely still camera; a moving point/spot light and moving occluder cast sweeping shadows over a static matte + glossy floor. | Lighting & specular invalidation with zero camera/geometry motion. | Smearing or frozen shadows on "unchanged" static tiles; temporal phase detachment when shadows run at 15–30 Hz. |
| **6. Strafing parallax & specular (`strafe_parallax`)** | Sideways translation behind narrow pillars facing glossy/metallic surfaces and a semi-transparent glass pane. | Disocclusion tile-granularity amplification + view-vector specular shifts + transparency. | Real dirty-tile % exploding far past 20%; specular swimming; glass/background mixing errors. |
| **7. Whip-pan & camera cut (`whip_and_cut`)** | Instant 100% camera cuts (non-harmonic `1.63 s` period) and `500°/sec` 180° flicks. | Worst-case provisioning & coarse-to-fine velocity fallback. | Black void frames, mosaic patch pop-in, deadline stalls, or convergence exceeding 25–40 ms. |

## Required diagnostic views (CLI + hotkeys)

Every rendering mode must support clean inspection views so both humans and automated scripts can audit scheduler behavior without guessing:
- `final`: tone-mapped display output (plus toggleable late 1×1 HUD).
- `priority`: live heatmap of tile priority score (`VisualError × ShiftedGazeWeight × ExpectedLifetime`).
- `tier`: color-coded resolution/provenance map (`1×1 fresh`, `1×1 cached`, `2×2 medium`, `4×4 coarse`, `trailing starved`, `unshaded age=255`).
- `velocity`: screen-space velocity + shifted gaze spotlight + Focus of Expansion reticle overlay.
- `error_diff`: live amplified difference vs. matched-timestamp ground truth (for offline/stepping verification).

## Equal-compute comparison controls

All experiments compare against matched-timestamp references at identical GPU millisecond budgets and display targets:
1. **Native full render** (`1×1` every refresh — ground truth & cost ceiling).
2. **Continuous leading-edge coarse-to-fine** (primary candidate).
3. **Continuous uniform/static-foveal** (control isolating leading-edge + expected-lifetime ROI).
4. **Incumbent baseline:** `50–67%` internal resolution + Temporal Upscaling + VRS + Late Frame Warp.
5. **Surface-space baseline (Phase E4+):** High-Hz Visibility Buffer + Surface-Space Irradiance Cache.
