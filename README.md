# Continuous Render Lab

A Direct3D 12 rendering experiment investigating **display-driven, asynchronous, persistent temporal rendering** modeled on human visual persistence: reusing unchanged tiles on small moves, focusing shading throughput on changed tiles and the **leading edge of motion** prioritized in 4 dimensions, and degrading gracefully to a coherent coarse average/blur on large high-velocity moves until the camera stabilizes.

Read [experiment-plan.md](experiment-plan.md) for the falsification-first experiment plan, [research.md](research.md) for the 9-block Tile µarch, tile size/shape matrix, and vision-science grounding, and [test-scene.md](test-scene.md) for the Continuity Lab design. [AGENTS.md](AGENTS.md) records the engineering, zero-comment, SemVer, CLI, and measurement rules. See [DEVLOG.md](DEVLOG.md) for development history.

## Current baseline (`v0.4.0`)

Interactive **4D Tile µarch Demo** implementing the core GPU tile pipeline in Shader Model 6.0 (`shaders/tile_uarch.hlsl` + `shaders/present.hlsl`) with **Tile-Based Cook-Torrance GGX PBR Lighting**, **512×512×4 10-mip D3D12 Texture2DArray PBR Materials** (albedo, Sobel tangent-space normal maps, roughness, metallic sampled with 8× anisotropic `SampleGrad`), **ray-marched dynamic soft shadows**, **per-tile light-volume & glossy-specular invalidation**, an **Auto-Calibrated `%`-of-Deadline Load Controller** (`alu` and `ray_bw`), and full CLI observability:
- **3-Pass GPU Tile µarch Pipeline**:
  1. `tile_feeder_score_cs.cso` — Front-End Feeder, ping-pong persistent cache reprojection (Catmull-Rom + velocity directional blur + `4×4` coarse fallback), Tile State Directory (`R32G32_UINT`), and **4-Dimension Priority Scorer** (`E` Error, `G` Shifted Leading-Edge Gaze, `L` Expected Screen Lifetime / Cache ROI, `T` Temporal/Deceleration Urgency).
  2. `tile_queue_admit_cs.cso` — 8-bin GPU Priority-Bucketed Queue with Morton Z-order spatial coalescing, deadline cap eviction, trailing-edge starvation, and GPU `ExecuteIndirect` argument emission.
  3. `tile_execute_cs.cso` — GPU `ExecuteIndirect` selective `1×1` shading of admitted tiles only, updating pixel provenance (`age = 0`) and atomic tile `published_version`.
- **Interactive Controls**:
  - `SPACE`: toggle between **`slow_object`** (stationary camera + slow moving sphere — **only the moving object's tiles light up**) and **`full_motion_4d`** (full-screen 4-direction sweep `Right → Left → Up → Down` — **only the leading-edge tiles light up** while trailing edges starve and fast interiors fall back to coarse blur).
  - `1–8`: direct scenarios (`1` `slow_object`, `2` `full_motion_4d`, `3` `pan_right`, `4` `pan_left`, `5` `tilt_up`, `6` `tilt_down`, `7` `forward_foe`, `8` `dynamic_light` sweeping shadow lamp on still camera).
  - `G`: instant toggle to hide/show the tile grid, update highlights, and shifted-gaze ring so you can view the pure rendered image (`CLEAN`) cleanly.
  - `I`: toggle per-tile **Light & Specular Invalidation** on/off (turn off during `8` `dynamic_light` to observe frozen shadows vs. localized shadow-cone tile updates!).
  - `J`: toggle **Mipmapped 2D PBR Textures + Normal/Roughness Maps** on/off.
  - `V` / `T`: cycle diagnostic views (`tiles_4d`, `final`, `priority_4d`, `dims_split` 4-quadrant E/G/L/T breakdown).
  - `S`: live **Tile Size & Shape** switcher (`16×16`, `8×8`, `32×32`, `4×16`, `16×4`, `8×16`, `16×8`) with zero GPU reallocation and live SRAM + invalidation amplification readout.
  - `B`: cycle tile admission budget (`18%`, `25%`, `10%`, `5%`, `50%`, `100%`).
  - `L`: toggle Leading-Edge 4D prioritization on/off (A/B compare!).
  - `U`: toggle Persistent Cache Reuse on/off (`off` forces 100% fullscreen update every refresh for live perf/quality A/B!).
  - `F1`–`F5`: auto-calibrated **`1%`, `25%`, `50%`, `99%`, `150%` (overload)** load presets calibrated against your monitor's exact refresh deadline.
  - `K`: toggle load model between `alu` (compute math) and `ray_bw` (multi-ray ambient occlusion/shadow marches + texture bandwidth fetches) and auto-recalibrate.
  - `F`: toggle Coarse Velocity Blur fallback on/off.
  - `O`: toggle 2D HUD + frametime graph. `P`: pause. `R`: reset. `-`/`=`: synthetic shader stress. `WASD`/`Q`/`E` + Arrow keys / Mouse drag / Right-click (`M`): manual camera.

## Build and run on Windows ARM64

```powershell
cmake -S . -B build -G 'Visual Studio 17 2022' -A ARM64
cmake --build build --config Release
./build/Release/continuous_render_lab.exe
```

## CLI foundation

```powershell
./build/Release/continuous_render_cli.exe help
./build/Release/continuous_render_cli.exe start
./build/Release/continuous_render_cli.exe instances
./build/Release/continuous_render_cli.exe status <pid>
./build/Release/continuous_render_cli.exe trace <pid> 64
./build/Release/continuous_render_cli.exe toggle <pid>
./build/Release/continuous_render_cli.exe set <pid> scenario full_motion_4d
./build/Release/continuous_render_cli.exe set <pid> load_kind ray_bw
./build/Release/continuous_render_cli.exe set <pid> load_pct 99
./build/Release/continuous_render_cli.exe set <pid> tile_shape 4x16
./build/Release/continuous_render_cli.exe set <pid> view dims_split
./build/Release/continuous_render_cli.exe stop <pid>
./scripts/run_load_scaling_sweep.ps1
```
