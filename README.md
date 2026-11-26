# Continuous Render Lab

A Direct3D 12 rendering experiment investigating **display-driven, asynchronous, persistent temporal rendering** modeled on human visual persistence: reusing unchanged regions on small moves, focusing shading throughput on changed tiles and the **leading edge of motion**, and falling back gracefully to a coherent coarse average/blur on large high-velocity moves until the camera stabilizes.

Read [experiment-plan.md](experiment-plan.md) for the falsification-first experiment plan, [research.md](research.md) for the architecture, vision-science grounding, and engineering tradeoffs, and [test-scene.md](test-scene.md) for the proposed Continuity Lab test scene. [AGENTS.md](AGENTS.md) records the engineering, zero-comment, SemVer, CLI, and measurement rules. See [DEVLOG.md](DEVLOG.md) for development history.

## Current baseline (`v0.1.0`)

Project bootstrap matching the toolchain, dependency structure, Shader Model 6.0 `dxc.exe` pipeline, and engineering conventions of `Frame Warp Lab`:
- Minimal standalone Windows C++20 / Direct3D 12 build skeleton (`continuous_render_lab.exe` and `continuous_render_cli.exe`) with offline SM 6.0 shader compilation (`shaders/passthrough.hlsl`).
- Optional NVIDIA Streamline SDK detection in gitignored `third_party/streamline/` (identical layout to `Frame Warp Lab`; standalone D3D12 build works with zero third-party drops).
- Initial planning documents (`experiment-plan.md`, `research.md`, `test-scene.md`) ready for plan refinement before implementing the renderer core.

## Build and run on Windows ARM64

With Visual Studio 2022 C++ Build Tools, the ARM64 compiler, Windows SDK, and CMake installed, run in PowerShell from this folder:

```powershell
cmake -S . -B build -G 'Visual Studio 17 2022' -A ARM64
cmake --build build --config Release
./build/Release/continuous_render_cli.exe help
```

Use `--config Debug` to enable the D3D12 debug layer as renderer passes are added, or `--config Release` for low-overhead ARM64 pacing measurements. To enable optional NVIDIA Streamline/Reflex/DLSS-G comparisons locally, place the NVIDIA Streamline ARM64 SDK inside `third_party/streamline/` (gitignored) before configuring CMake.

## CLI foundation

The console executable (`continuous_render_cli.exe`) emits machine-readable JSON and uses exit code `0` for success and `1` for errors.

Implemented in `v0.1.0`:
- `help`: prints schema version and available commands.
- `version`: reports build version and Streamline compilation flag.
- `capabilities`: queries a default D3D12 adapter for hardware identity, VRAM, DXGI tearing support, and Variable Rate Shading tier/tile size.

Planned as subsystems land (mirroring `Frame Warp Lab`'s agent-first control surface):
- `start`, `instances`, `status`, `events`, `trace`, `set`, `pause`, `resume`, `reset`, `step`, `capture`, `resize`, `render_size`, and `stop`, plus experiment-specific policy controls (`scheduler_policy`, `leading_edge_weight`, `velocity_coarse_threshold`, `decel_prewarm`, `cache_space`, `layer_rates`).
