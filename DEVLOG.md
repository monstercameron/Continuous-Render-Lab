# Development log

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
