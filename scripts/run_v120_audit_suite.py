import json
import math
import os
import shutil
import subprocess
import time
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLI = os.path.join(ROOT, "build", "Release", "continuous_render_cli.exe")
CAP_DIR = os.path.join(ROOT, "build", "Release", "captures")
OUT_JSON = os.path.join(ROOT, "benchmarks", "v120_audit_suite.json")
os.makedirs(os.path.dirname(OUT_JSON), exist_ok=True)
_TAG = 9100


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


def sample_gpu_metrics(pid, warmup_sec=0.8, samples=16, dt_sec=0.05):
    time.sleep(warmup_sec)
    f_list, q_list, e_list, p_list, sh_list, ca_list, px_list = [], [], [], [], [], [], []
    last_st = {}
    for _ in range(samples):
        st = cli("status", pid)
        last_st = st
        g = st["gpu_us"]
        t = st["tile_uarch"]
        if g["feeder"] >= 0 and t["total"] > 0:
            f_list.append(g["feeder"])
            q_list.append(g["queue"])
            e_list.append(g["execute"])
            p_list.append(g["present"])
            sh_list.append(100.0 * t["shaded"] / t["total"])
            ca_list.append(100.0 * t["cached"] / t["total"])
            px_list.append(t["shaded_pixels"])
        time.sleep(dt_sec)
    def med(xs):
        if not xs:
            return -1.0
        s = sorted(xs)
        return float(s[len(s) // 2])
    f_m, q_m, e_m, p_m = med(f_list), med(q_list), med(e_list), med(p_list)
    win = last_st.get("window", {})
    return {
        "width": win.get("width", last_st.get("client_width", 0)),
        "height": win.get("height", last_st.get("client_height", 0)),
        "feeder_us": round(f_m, 1),
        "queue_us": round(q_m, 1),
        "execute_us": round(e_m, 1),
        "present_us": round(p_m, 1),
        "total_gpu_us": round(f_m + q_m + e_m + p_m, 1),
        "shaded_tiles_pct": round(med(sh_list), 2),
        "cached_tiles_pct": round(med(ca_list), 2),
        "shaded_pixels": int(med(px_list)),
        "anchor_vram_mb": round(last_st.get("anchor_vram_bytes", 0) / (1024.0 * 1024.0), 2),
        "dir_sram_kb": round(last_st.get("directory_sram_bytes", 0) / 1024.0, 1),
        "ecs_renderables": last_st.get("tactical_range", {}).get("ecs_renderables", 0),
    }


def step_and_capture(pid, steps, expected_w=1280, expected_h=720):
    global _TAG
    tag = _TAG
    _TAG += 1
    ppm = os.path.join(CAP_DIR, f"capture_{tag}.ppm")
    if os.path.exists(ppm):
        os.remove(ppm)
    cli("step_capture", pid, steps, tag)
    deadline = time.time() + 20.0
    min_bytes = expected_w * expected_h * 3
    while time.time() < deadline:
        if os.path.exists(ppm) and os.path.getsize(ppm) >= min_bytes:
            time.sleep(0.02)
            return Image.open(ppm).convert("RGB")
        time.sleep(0.02)
    raise RuntimeError(f"Timed out waiting for capture_{tag}.ppm")


def compute_psnr(img_a, img_b):
    ab = img_a.tobytes()
    bb = img_b.tobytes()
    sq = 0.0
    for i in range(0, len(ab), 3):
        dr = ab[i] - bb[i]
        dg = ab[i + 1] - bb[i + 1]
        db = ab[i + 2] - bb[i + 2]
        sq += dr * dr + dg * dg + db * db
    mse = sq / len(ab)
    return 99.0 if mse < 1e-9 else 10.0 * math.log10((255.0 * 255.0) / mse)


def compute_ssim(img_a, img_b):
    la = img_a.convert("L").tobytes()
    lb = img_b.convert("L").tobytes()
    w, h = img_a.size
    c1 = (0.01 * 255.0) ** 2
    c2 = (0.03 * 255.0) ** 2
    ssim_sum = 0.0
    blocks = 0
    for by in range(0, h - 7, 16):
        for bx in range(0, w - 7, 16):
            sa = sb = sa2 = sb2 = sab = 0.0
            for dy in range(8):
                off = (by + dy) * w + bx
                for dx in range(8):
                    va = la[off + dx]
                    vb = lb[off + dx]
                    sa += va
                    sb += vb
                    sa2 += va * va
                    sb2 += vb * vb
                    sab += va * vb
            n = 64.0
            ma, mb = sa / n, sb / n
            va = max(0.0, sa2 / n - ma * ma)
            vb = max(0.0, sb2 / n - mb * mb)
            cov = sab / n - ma * mb
            ssim_sum += ((2.0 * ma * mb + c1) * (2.0 * cov + c2)) / max((ma * ma + mb * mb + c1) * (va + vb + c2), 1e-9)
            blocks += 1
    return ssim_sum / max(1, blocks)


def run_resolution_scaling(pid):
    res_report = {}
    cli("resume", pid)
    for scene in ("range", "corridor"):
        res_report[scene] = {}
        for label, w, h in (("720p", 1280, 720), ("1080p", 1920, 1080), ("1440p", 2560, 1440), ("4K", 3840, 2160)):
            cli("resize", pid, w, h)
            time.sleep(0.4)
            configure(
                pid, scene=scene, scenario="pan_right", overlay="off", view="final", tile_grid="off",
                async_present="off", governor="off", load_pct=0, stress=0, fixed_dt_us=8333,
                target_fps=120, pacer="unlocked", tile_shape="16x16", coarse_blur="off",
                leading_edge="on", per_tile_pub="on", pixel_budget="on", time_anchor="on",
                persistent_sched="on", scene_density="standard", half_res_baseline="off",
            )
            configure(pid, cache_reuse="off", tile_budget=100)
            m_full = sample_gpu_metrics(pid)
            configure(pid, cache_reuse="on", tile_budget=18)
            m_4d = sample_gpu_metrics(pid)
            res_report[scene][label] = {
                "full_100": m_full,
                "selective_18": m_4d,
                "execute_speedup": round(m_full["execute_us"] / max(1.0, m_4d["execute_us"]), 2),
                "total_speedup": round(m_full["total_gpu_us"] / max(1.0, m_4d["total_gpu_us"]), 2),
            }
    cli("resize", pid, 1280, 720)
    time.sleep(0.3)
    return res_report


def run_vrs_equal_compute(pid):
    vrs_report = {}
    cases = [
        ("range_pan", "range", "pan_right", 40),
        ("range_foe", "range", "forward_foe", 40),
        ("corridor_pan", "corridor", "pan_right", 40),
        ("corridor_slow", "corridor", "slow_object", 52),
    ]
    for label, scene, scen, warm in cases:
        base_cfg = dict(
            scene=scene, scenario=scen, overlay="off", view="final", tile_grid="off",
            async_present="off", governor="off", load_pct=0, stress=0, fixed_dt_us=8333,
            target_fps=120, pacer="unlocked", tile_shape="16x16", coarse_blur="off",
            leading_edge="on", per_tile_pub="on", pixel_budget="on", time_anchor="on",
            persistent_sched="on", scene_density="standard",
        )
        cli("pause", pid)
        configure(pid, **base_cfg, cache_reuse="off", tile_budget=100, half_res_baseline="off")
        cli("reset", pid)
        ref_imgs = [step_and_capture(pid, warm + 1)] + [step_and_capture(pid, 1) for _ in range(5)]

        configure(pid, **base_cfg, cache_reuse="off", tile_budget=100, half_res_baseline="on")
        cli("reset", pid)
        vrs_imgs = [step_and_capture(pid, warm + 1)] + [step_and_capture(pid, 1) for _ in range(5)]

        configure(pid, **base_cfg, cache_reuse="on", tile_budget=18, half_res_baseline="off")
        cli("reset", pid)
        s4d_imgs = [step_and_capture(pid, warm + 1)] + [step_and_capture(pid, 1) for _ in range(5)]

        vrs_psnr = [compute_psnr(r, t) for r, t in zip(ref_imgs, vrs_imgs)]
        vrs_ssim = [compute_ssim(r, t) for r, t in zip(ref_imgs, vrs_imgs)]
        s4d_psnr = [compute_psnr(r, t) for r, t in zip(ref_imgs, s4d_imgs)]
        s4d_ssim = [compute_ssim(r, t) for r, t in zip(ref_imgs, s4d_imgs)]

        cli("resume", pid)
        configure(pid, **base_cfg, cache_reuse="off", tile_budget=100, half_res_baseline="on")
        m_vrs = sample_gpu_metrics(pid, warmup_sec=0.5, samples=12)
        configure(pid, **base_cfg, cache_reuse="on", tile_budget=18, half_res_baseline="off")
        m_4d = sample_gpu_metrics(pid, warmup_sec=0.5, samples=12)

        vrs_report[label] = {
            "vrs_2x2_25pct": {
                "psnr_mean_db": round(sum(vrs_psnr) / len(vrs_psnr), 2),
                "ssim_mean": round(sum(vrs_ssim) / len(vrs_ssim), 4),
                "shaded_pixels": m_vrs["shaded_pixels"],
                "shaded_px_pct": round(100.0 * m_vrs["shaded_pixels"] / (1280.0 * 720.0), 1),
                "total_gpu_us": m_vrs["total_gpu_us"],
                "execute_us": m_vrs["execute_us"],
            },
            "selective_4d_18pct": {
                "psnr_mean_db": round(sum(s4d_psnr) / len(s4d_psnr), 2),
                "ssim_mean": round(sum(s4d_ssim) / len(s4d_ssim), 4),
                "shaded_pixels": m_4d["shaded_pixels"],
                "shaded_px_pct": round(100.0 * m_4d["shaded_pixels"] / (1280.0 * 720.0), 1),
                "total_gpu_us": m_4d["total_gpu_us"],
                "execute_us": m_4d["execute_us"],
            },
            "psnr_advantage_db": round((sum(s4d_psnr) - sum(vrs_psnr)) / len(vrs_psnr), 2),
            "ssim_advantage": round((sum(s4d_ssim) - sum(vrs_ssim)) / len(vrs_ssim), 4),
        }
    return vrs_report


def run_scene_complexity(pid):
    comp_report = {}
    cli("resume", pid)
    for density in ("standard", "heavy"):
        configure(
            pid, scene="range", scenario="pan_right", overlay="off", view="final", tile_grid="off",
            async_present="off", governor="off", load_pct=0, stress=0, fixed_dt_us=8333,
            target_fps=120, pacer="unlocked", tile_shape="16x16", coarse_blur="off",
            leading_edge="on", per_tile_pub="on", pixel_budget="on", time_anchor="on",
            persistent_sched="on", scene_density=density, half_res_baseline="off",
        )
        configure(pid, cache_reuse="off", tile_budget=100)
        m_full = sample_gpu_metrics(pid)
        configure(pid, cache_reuse="on", tile_budget=18)
        m_4d = sample_gpu_metrics(pid)

        cli("pause", pid)
        configure(pid, cache_reuse="off", tile_budget=100)
        cli("reset", pid)
        ref_img = step_and_capture(pid, 41)
        configure(pid, cache_reuse="on", tile_budget=18)
        cli("reset", pid)
        tst_img = step_and_capture(pid, 41)
        cli("resume", pid)

        comp_report[density] = {
            "renderables": m_full["ecs_renderables"],
            "full_100": m_full,
            "selective_18": m_4d,
            "total_speedup": round(m_full["total_gpu_us"] / max(1.0, m_4d["total_gpu_us"]), 2),
            "execute_speedup": round(m_full["execute_us"] / max(1.0, m_4d["execute_us"]), 2),
            "psnr_db": round(compute_psnr(ref_img, tst_img), 2),
            "ssim": round(compute_ssim(ref_img, tst_img), 4),
        }
    configure(pid, scene_density="standard")
    return comp_report


def run_cancellation_and_async_test(pid):
    cli("resume", pid)
    configure(
        pid, scene="corridor", scenario="pan_right", overlay="off", view="final", tile_grid="off",
        async_present="on", per_tile_pub="on", pixel_budget="on", time_anchor="on",
        persistent_sched="on", tile_shape="16x16", tile_budget=40, cache_reuse="on",
        coarse_blur="off", governor="off", fixed_dt_us=0, target_fps=120, pacer="deadline",
        load_kind="ray_bw", load_pct=220, half_res_baseline="off",
    )
    cli("calibrate", pid)
    for _ in range(80):
        st = cli("status", pid)
        if st["load"]["calibrated"]:
            break
        time.sleep(0.1)
    st0 = cli("status", pid)
    c0 = st0.get("cancelled_paint_jobs", 0)
    p0 = st0.get("present_count", 0)
    t0 = time.time()
    max_mid_pub = 0
    for _ in range(8):
        time.sleep(0.28)
        cli("cut", pid)
        st_cur = cli("status", pid)
        max_mid_pub = max(max_mid_pub, st_cur.get("mid_paint_published_tiles", 0))
    time.sleep(0.4)
    st1 = cli("status", pid)
    elapsed = max(0.01, time.time() - t0)
    configure(pid, load_pct=0, async_present="off")
    return {
        "cancelled_jobs_triggered": st1.get("cancelled_paint_jobs", 0) - c0,
        "present_hz": round((st1.get("present_count", 0) - p0) / elapsed, 1),
        "async_paint_hz": st1["async_scanout"]["paint_hz"],
        "max_mid_paint_published_tiles": max_mid_pub,
        "reused_presents": st1["async_scanout"]["reused_presents"],
    }


def run_480hz_128pose_check(pid):
    cli("pause", pid)
    base_cfg = dict(
        scene="range", scenario="pan_right", overlay="off", view="final", tile_grid="off",
        async_present="off", governor="off", load_pct=0, stress=0, fixed_dt_us=2083,
        target_fps=480, pacer="unlocked", tile_shape="16x16", coarse_blur="off",
        leading_edge="on", per_tile_pub="on", pixel_budget="on", time_anchor="on",
        persistent_sched="on", scene_density="standard", half_res_baseline="off",
    )
    configure(pid, **base_cfg, cache_reuse="off", tile_budget=100)
    cli("reset", pid)
    ref_img = step_and_capture(pid, 125)
    configure(pid, **base_cfg, cache_reuse="on", tile_budget=18)
    cli("reset", pid)
    tst_img = step_and_capture(pid, 125)
    st = cli("status", pid)
    return {
        "simulated_ms": round(125 * 2.083, 1),
        "anchor_pose_slots": 128,
        "retention_capacity_ms_at_480hz": round(128 * 1000.0 / 480.0, 1),
        "anchor_vram_mb": round(st.get("anchor_vram_bytes", 0) / (1024.0 * 1024.0), 2),
        "psnr_at_260ms_db": round(compute_psnr(ref_img, tst_img), 2),
        "ssim_at_260ms": round(compute_ssim(ref_img, tst_img), 4),
    }


def main():
    pid = start_app()
    report = {
        "hw_counters_tools": {
            "ncu_available": shutil.which("ncu") is not None,
            "pixtool_available": shutil.which("pixtool") is not None,
        }
    }
    try:
        report["resolution_scaling"] = run_resolution_scaling(pid)
        report["equal_compute_vrs_2x2_vs_4d"] = run_vrs_equal_compute(pid)
        report["scene_complexity_scaling"] = run_scene_complexity(pid)
        report["obsolete_paint_cancellation"] = run_cancellation_and_async_test(pid)
        report["pose_retention_480hz_128slots"] = run_480hz_128pose_check(pid)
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
