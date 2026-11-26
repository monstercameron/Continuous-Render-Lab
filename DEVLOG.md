# Development log

## v0.1.1 — Prioritize 9-block Tile µarch and Tile Size/Shape research in experiment plan

- Elevated the **Tile Microarchitecture** to top priority across `research.md` and `experiment-plan.md`, specifying all 9 hardware-emulated D3D12 SM 6.0 blocks (Front-End Feeder, On-Chip Tile State Directory SRAM, Prioritization Engine, 8–16 Bin Priority-Bucketed Queue + Deadline Evictor, JobType/Morton Coalescer, Typed Job Execution Units, Closed-Loop Budget Governor, Atomic Tile Version Controller + History Firewall, and Reserved Warp/Scanout Lane).
- Added a dedicated **Tile Size & Shape Research Matrix** (`E2`) comparing square sizes (`4×4`, `8×8`, `16×16`, `32×32`), motion-aligned rectangular strips (`4×16`, `8×16`, `16×4`, `16×8`), eccentricity quadtrees, staggered bricks, and **Hierarchical `16×16` macro-tiles with `4×4` sub-tile dirty bitmasks** across 6 explicit µarch metrics (invalidation amplification, directory SRAM KB, scheduler µs, wave/execution efficiency, DRAM sector bandwidth, and tile-boundary seams).
- Bumped `CMakeLists.txt` to `0.1.1`; documentation-only plan refinement (no runtime shader/C++ behavior changed).

## v0.1.0 — Project bootstrap, build skeleton, and falsification-first research plan

- Created **Continuous Render Lab** on the Desktop matching the repository layout, Windows ARM64 C++20 / D3D12 / HLSL SM 6.0 (`dxc.exe`) toolchain, optional `third_party/streamline/` detection, `.gitignore`, and engineering/observability standards (`AGENTS.md`) of `Frame Warp Lab`.
- Authored initial architecture and planning documents:
  - `research.md`: formalizes display-clock-driven continuous rendering grounded in human vision (spatiotemporal CSF, saccadic suppression, smooth pursuit vs. retinal slip, anticipatory leading-edge gaze, Focus of Expansion), introduces the `VisualError × ShiftedGazeWeight × ExpectedScreenLifetime / Cost` scheduler and deceleration pre-warming model, and explicitly documents the five hard engineering constraints (screen-space vs. surface-space caching, DRAM bandwidth/Amdahl's Law, temporal phase mismatch, worst-case 1%-low bursts, and WDDM/SIMT limits).
  - `experiment-plan.md`: defines a 10-phase falsification-first roadmap (`E0–E9`) prioritizing display pacing, input latency, and perceptual convergence, with explicit open design decisions for plan refinement prior to renderer implementation.
  - `test-scene.md`: designs the 7-station **Continuity Lab** obstacle course (`micro_drift`, `turn_sweep`, `smooth_pursuit`, `forward_foe`, `dynamic_light`, `strafe_parallax`, `whip_and_cut`) plus diagnostic views and equal-compute baselines.
- Added minimal zero-comment bootstrap sources (`src/main.cpp`, `src/cli.cpp`, `shaders/passthrough.hlsl`) and `CMakeLists.txt` (`v0.1.0`) so the build pipeline and JSON CLI (`help`, `version`, `capabilities`) compile and verify cleanly out of the box.
- Verified zero-warning Windows ARM64 Release build (`MSVC 19.44`, Windows SDK `10.0.26100.0`, `dxc.exe` SM 6.0 `passthrough_vs.cso` / `passthrough_ps.cso`) and live CLI smoke tests (`help`, `version`, `capabilities`) reporting `NVIDIA RTX Spark N1X (6144-core Blackwell RTX GPU)`, `98290 MiB` VRAM, `allow_tearing_supported: true`, `vrs_tier: 2`, `vrs_tile_size: 16`.
- Limitations: no live D3D12 render loop, Continuity Lab scene, or scheduler passes are implemented yet; this version establishes the buildable skeleton and planning baseline for refinement.
