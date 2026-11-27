import json
import math
import os
import subprocess
import time
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLI = os.path.join(ROOT, "build", "Release", "continuous_render_cli.exe")
CAP_DIR = os.path.join(ROOT, "build", "Release", "captures")
OUT_JSON = os.path.join(ROOT, "benchmarks", "dual_cadence_480hz_v110.json")
os.makedirs(os.path.dirname(OUT_JSON), exist_ok=True)
_TAG = 7100


def cli(*args):
    cp = subprocess.run([CLI, *map(str, args)], capture_output=True, text=True)
    data = json.loads(cp.stdout.strip())
    if not data.get("ok"):
        raise RuntimeError(f"CLI error for {args}: {data}")
    return data


def start_app():
    subprocess.run(
        ["powershell", "-Command", "Stop-Process -Name continuous_render_lab -Force -ErrorAction SilentlyContinue"],
        capture_output=True,
    )
    time.sleep(0.3)
    pid = cli("start")["pid"]
    for _ in range(100):
        time.sleep(0.1)
        try:
            st = cli("status", pid)
            if st.get("running") and st.get("present_count", 0) >= 5:
                return pid
        except Exception:
            pass
    raise RuntimeError("App startup timed out")


def configure(pid, **kwargs):
    for k, v in kwargs.items():
        cli("set", pid, k, str(v))


def capture_image(pid):
    global _TAG
    tag = _TAG
    _TAG += 1
    ppm = os.path.join(CAP_DIR, f"capture_{tag}.ppm")
    if os.path.exists(ppm):
        os.remove(ppm)
    cli("capture", pid, tag)
    deadline = time.time() + 15.0
    while time.time() < deadline:
        if os.path.exists(ppm) and os.path.getsize(ppm) >= 1280 * 720 * 3:
            time.sleep(0.03)
            return Image.open(ppm).convert("RGB")
        time.sleep(0.03)
    raise RuntimeError(f"Timed out waiting for capture_{tag}.ppm")


def image_psnr_and_seam(ref_img, tst_img):
    w, h = ref_img.size
    rb = ref_img.tobytes()
    tb = tst_img.tobytes()
    sq = 0.0
    for i in range(0, len(rb), 3):
        dr = rb[i] - tb[i]
        dg = rb[i + 1] - tb[i + 1]
        db = rb[i + 2] - tb[i + 2]
        sq += dr * dr + dg * dg + db * db
    mse = sq / (w * h * 3)
    psnr = 99.0 if mse < 1e-9 else 10.0 * math.log10((255.0 * 255.0) / mse)

    b_sum = i_sum = rb_sum = ri_sum = 0.0
    b_cnt = i_cnt = 0
    for y in range(1, h - 1):
        is_yb = (y % 16 == 0)
        if not is_yb and (y % 4 != 1):
            continue
        row = y * w * 3
        prow = (y - 1) * w * 3
        for x in range(1, w - 1):
            is_xb = (x % 16 == 0)
            if not is_xb and not is_yb and (x % 4 != 1):
                continue
            idx = row + x * 3
            gx = abs(tb[idx] - tb[idx - 3]) + abs(tb[idx + 1] - tb[idx - 2]) + abs(tb[idx + 2] - tb[idx - 1])
            gy = abs(tb[idx] - tb[prow + x * 3]) + abs(tb[idx + 1] - tb[prow + x * 3 + 1]) + abs(tb[idx + 2] - tb[prow + x * 3 + 2])
            rgx = abs(rb[idx] - rb[idx - 3]) + abs(rb[idx + 1] - rb[idx - 2]) + abs(rb[idx + 2] - rb[idx - 1])
            rgy = abs(rb[idx] - rb[prow + x * 3]) + abs(rb[idx + 1] - rb[prow + x * 3 + 1]) + abs(rb[idx + 2] - rb[prow + x * 3 + 2])
            if is_xb:
                b_sum += gx
                rb_sum += rgx
                b_cnt += 1
            elif x % 4 == 1:
                i_sum += gx
                ri_sum += rgx
                i_cnt += 1
            if is_yb:
                b_sum += gy
                rb_sum += rgy
                b_cnt += 1
            elif y % 4 == 1:
                i_sum += gy
                ri_sum += rgy
                i_cnt += 1
    seam = (b_sum / max(1, b_cnt)) / max(1e-6, i_sum / max(1, i_cnt))
    rseam = (rb_sum / max(1, b_cnt)) / max(1e-6, ri_sum / max(1, i_cnt))
    return round(psnr, 2), round(seam - rseam, 4)


def sample_live_gpu(pid, settle_s=0.6, sample_s=1.0):
    time.sleep(settle_s)
    st0 = cli("status", pid)
    t0 = time.perf_counter()
    f_us, q_us, e_us, p_us, tot_us = [], [], [], [], []
    shaded_list, cached_list, mid_pub_list = [], [], []
    while time.perf_counter() - t0 < sample_s:
        st = cli("status", pid)
        g = st["gpu_us"]
        if g["feeder"] >= 0:
            f_us.append(g["feeder"])
            q_us.append(g["queue"])
            e_us.append(g["execute"])
            p_us.append(g["present"])
            tot_us.append(g["feeder"] + g["queue"] + g["execute"] + g["present"])
        shaded_list.append(st["tile_uarch"]["shaded"])
        cached_list.append(st["tile_uarch"]["cached"])
        mid_pub_list.append(st["mid_paint_published_tiles"])
        time.sleep(0.05)
    st1 = cli("status", pid)
    elapsed = max(time.perf_counter() - t0, 1e-4)
    present_hz = (st1["present_count"] - st0["present_count"]) / elapsed
    mean_tot = sum(tot_us) / max(1, len(tot_us))
    return {
        "present_hz": round(present_hz, 1),
        "paint_hz": round(st1["async_scanout"]["paint_hz"], 1),
        "reused_presents": st1["async_scanout"]["reused_presents"],
        "feeder_us": round(sum(f_us) / max(1, len(f_us)), 1),
        "queue_us": round(sum(q_us) / max(1, len(q_us)), 1),
        "execute_us": round(sum(e_us) / max(1, len(e_us)), 1),
        "present_us": round(sum(p_us) / max(1, len(p_us)), 1),
        "total_gpu_us": round(mean_tot, 1),
        "gpu_ms_per_sec_at_480hz": round(mean_tot * 480.0 / 1000.0, 1),
        "mean_shaded_tiles": round(sum(shaded_list) / max(1, len(shaded_list)), 1),
        "mean_cached_tiles": round(sum(cached_list) / max(1, len(cached_list)), 1),
        "max_mid_paint_published_tiles": max(mid_pub_list) if mid_pub_list else 0,
        "anchor_vram_bytes": st1["anchor_vram_bytes"],
    }


def measure_quality_at_480hz(pid, scene, scenario, steps, ref_img, cfg):
    cli("pause", pid)
    merged = dict(
        scene=scene, scenario=scenario, overlay="off", view="final", tile_grid="off",
        async_present="off", governor="off", load_pct=0, stress=0, fixed_dt_us=2083,
        target_fps=480, pacer="unlocked", coarse_blur="off", leading_edge="on",
        cache_reuse="on"
    )
    merged.update(cfg)
    configure(pid, **merged)
    cli("reset", pid)
    cli("step", pid, steps)
    tst = capture_image(pid)
    psnr, seam_ex = image_psnr_and_seam(ref_img, tst)
    return {"psnr_db": psnr, "seam_excess": seam_ex}


def main():
    pid = start_app()
    report = {"scenes": {}, "ablations": {}}
    try:
        for scene in ("range", "corridor"):
            # Deterministic 480Hz reference (180 frames = 0.375s of pan_right)
            cli("pause", pid)
            configure(
                pid, scene=scene, scenario="pan_right", overlay="off", view="final", tile_grid="off",
                async_present="off", governor="off", load_pct=0, stress=0, fixed_dt_us=2083,
                target_fps=480, pacer="unlocked", tile_shape="16x16", tile_budget=100,
                coarse_blur="off", leading_edge="on", cache_reuse="off",
                per_tile_pub="off", pixel_budget="off", time_anchor="on", persistent_sched="on"
            )
            cli("reset", pid)
            cli("step", pid, 180)
            ref_480 = capture_image(pid)

            modes = [
                ("fullscreen_480hz", {
                    "async_present": "off", "tile_shape": "16x16", "tile_budget": 100, "cache_reuse": "off",
                    "per_tile_pub": "off", "pixel_budget": "off", "time_anchor": "on", "persistent_sched": "on",
                }, False),
                ("coupled_4pct_v100_baseline", {
                    "async_present": "off", "tile_shape": "16x16", "tile_budget": 4, "cache_reuse": "on",
                    "per_tile_pub": "off", "pixel_budget": "off", "time_anchor": "off", "persistent_sched": "off",
                }, True),
                ("coupled_4pct_16x16h_v110", {
                    "async_present": "off", "tile_shape": "16x16h", "tile_budget": 4, "cache_reuse": "on",
                    "per_tile_pub": "on", "pixel_budget": "on", "time_anchor": "on", "persistent_sched": "on",
                }, True),
                ("dual_cadence_480hz_async_pertile", {
                    "async_present": "on", "tile_shape": "16x16", "tile_budget": 18, "cache_reuse": "on",
                    "per_tile_pub": "on", "pixel_budget": "on", "time_anchor": "on", "persistent_sched": "on",
                }, False),
            ]
            scene_res = {}
            for name, cfg, do_qual in modes:
                qual = None
                if do_qual:
                    qual = measure_quality_at_480hz(pid, scene, "pan_right", 180, ref_480, cfg)
                # Live 480Hz throughput / GPU timing (unlocked for true GPU cost, deadline for dual cadence)
                pacer_mode = "deadline" if cfg["async_present"] == "on" else "unlocked"
                configure(
                    pid, scene=scene, scenario="pan_right", overlay="off", view="final", tile_grid="off",
                    governor="off", load_pct=0, stress=0, fixed_dt_us=0, target_fps=480,
                    pacer=pacer_mode, coarse_blur="off", leading_edge="on", **cfg
                )
                cli("reset", pid)
                cli("resume", pid)
                live = sample_live_gpu(pid, settle_s=0.5, sample_s=1.0)
                if cfg["async_present"] == "on":
                    # Effective GPU ms/s in dual cadence = paint_hz * (F+Q+E) + present_hz * P
                    paint_ms = (live["feeder_us"] + live["queue_us"] + live["execute_us"]) / 1000.0
                    pres_ms = live["present_us"] / 1000.0
                    live["effective_gpu_ms_per_sec"] = round(live["paint_hz"] * paint_ms + live["present_hz"] * pres_ms, 1)
                else:
                    live["effective_gpu_ms_per_sec"] = live["gpu_ms_per_sec_at_480hz"]
                scene_res[name] = {"live": live, "quality_480hz": qual}
            report["scenes"][scene] = scene_res

        # Direct A/B Ablations for Priorities 1, 2, 4, 5, 6
        # Priority 5: time_anchor=on (64-pose 0.25s) vs off (16-frame) at 480Hz Corridor pan_right
        cli("pause", pid)
        configure(pid, scene="corridor", scenario="pan_right", overlay="off", view="final",
                  async_present="off", fixed_dt_us=2083, target_fps=480, pacer="unlocked",
                  tile_shape="16x16", tile_budget=100, cache_reuse="off", coarse_blur="off")
        cli("reset", pid); cli("step", pid, 180)
        cor_ref = capture_image(pid)
        p5_off = measure_quality_at_480hz(pid, "corridor", "pan_right", 180, cor_ref,
                                          {"tile_shape": "16x16", "tile_budget": 4, "per_tile_pub": "on", "pixel_budget": "on", "time_anchor": "off", "persistent_sched": "on"})
        p5_on = measure_quality_at_480hz(pid, "corridor", "pan_right", 180, cor_ref,
                                         {"tile_shape": "16x16", "tile_budget": 4, "per_tile_pub": "on", "pixel_budget": "on", "time_anchor": "on", "persistent_sched": "on"})
        report["ablations"]["priority5_time_anchor_480hz_corridor"] = {"off_16frame": p5_off, "on_64pose_250ms": p5_on}

        # Priority 2: pixel_budget=on vs off on 16x16h 4% at 480Hz Corridor pan_right
        p2_off = measure_quality_at_480hz(pid, "corridor", "pan_right", 180, cor_ref,
                                          {"tile_shape": "16x16h", "tile_budget": 4, "per_tile_pub": "on", "pixel_budget": "off", "time_anchor": "on", "persistent_sched": "on"})
        p2_on = measure_quality_at_480hz(pid, "corridor", "pan_right", 180, cor_ref,
                                         {"tile_shape": "16x16h", "tile_budget": 4, "per_tile_pub": "on", "pixel_budget": "on", "time_anchor": "on", "persistent_sched": "on"})
        report["ablations"]["priority2_pixel_budget_16x16h_480hz_corridor"] = {"off_tile_count": p2_off, "on_pixel_budget": p2_on}

        # Priority 6: persistent_sched=on vs off Execute GPU us at 4% (144 tiles) & 18% (648 tiles) on Corridor & Range
        p6 = {}
        for scene in ("range", "corridor"):
            for b in (4, 18):
                for ps in ("off", "on"):
                    configure(pid, scene=scene, scenario="pan_right", overlay="off", view="final",
                              async_present="off", governor="off", load_pct=0, stress=0, fixed_dt_us=0,
                              target_fps=120, pacer="unlocked", tile_shape="16x16", tile_budget=b,
                              cache_reuse="on", coarse_blur="off", leading_edge="on",
                              per_tile_pub="on", pixel_budget="on", time_anchor="on", persistent_sched=ps)
                    cli("reset", pid); cli("resume", pid)
                    p6[f"{scene}_b{b}_ps_{ps}"] = sample_live_gpu(pid, settle_s=0.4, sample_s=0.8)
        report["ablations"]["priority6_persistent_sched"] = p6

        # Priority 1: per_tile_pub=on vs off under heavy sliced ray_bw 220% load
        p1 = {}
        for scene in ("range", "corridor"):
            configure(pid, scene=scene, scenario="full_motion_4d", overlay="off", view="final",
                      async_present="off", governor="off", load_kind="ray_bw", load_pct=0, stress=0,
                      fixed_dt_us=0, target_fps=120, pacer="deadline", tile_shape="16x16", tile_budget=35,
                      cache_reuse="on", coarse_blur="on", leading_edge="on",
                      pixel_budget="on", time_anchor="on", persistent_sched="on")
            cli("reset", pid); cli("resume", pid); cli("calibrate", pid)
            for _ in range(100):
                time.sleep(0.1)
                sc = cli("status", pid)
                if sc["load"]["calibrated"] and not sc["load"]["calibrating"]:
                    break
            for ptp in ("off", "on"):
                configure(pid, async_present="on", per_tile_pub=ptp, load_pct=220)
                p1[f"{scene}_ptp_{ptp}"] = sample_live_gpu(pid, settle_s=0.8, sample_s=1.5)
        report["ablations"]["priority1_per_tile_pub_overload"] = p1

        # Priority 4: anchor VRAM reduction
        report["ablations"]["priority4_sparse_anchor_vram"] = {
            "v100_dense_16slice_bytes": 185532416,
            "v110_sparse_pool_bytes": report["scenes"]["range"]["fullscreen_480hz"]["live"]["anchor_vram_bytes"],
            "reduction_factor": round(185532416 / max(1, report["scenes"]["range"]["fullscreen_480hz"]["live"]["anchor_vram_bytes"]), 2),
        }

        with open(OUT_JSON, "w") as f:
            json.dump(report, f, indent=2)
        print(json.dumps(report, indent=2))
    finally:
        try:
            cli("stop", pid)
        except Exception:
            pass


if __name__ == "__main__":
    main()
