import json
import math
import subprocess
import time
from pathlib import Path

from PIL import Image, ImageChops

LAB_DIR = Path(r"C:\Users\mreca\Desktop\Continuous Render Lab")
CLI_EXE = LAB_DIR / "build" / "Release" / "continuous_render_cli.exe"
APP_EXE = LAB_DIR / "build" / "Release" / "continuous_render_lab.exe"
CAP_DIR = LAB_DIR / "build" / "Release" / "captures"
OUT_JSON = LAB_DIR / "scripts" / "refresh_scaling_results.json"


def run_cli(*args):
    proc = subprocess.run(
        [str(CLI_EXE), *[str(a) for a in args]],
        capture_output=True,
        text=True,
        check=False,
    )
    txt = proc.stdout.strip()
    if not txt:
        return {"ok": False, "stderr": proc.stderr}
    try:
        return json.loads(txt)
    except json.JSONDecodeError:
        return {"ok": False, "raw": txt}


def wait_for_capture(tag, timeout_s=8.0):
    ppm = CAP_DIR / f"capture_{tag}.ppm"
    t0 = time.time()
    while time.time() - t0 < timeout_s:
        if ppm.exists() and ppm.stat().st_size > 100000:
            time.sleep(0.05)
            return Image.open(ppm).convert("RGB")
        time.sleep(0.02)
    raise RuntimeError(f"Capture {tag} timed out")


def wait_steps_done(pid, timeout_s=15.0):
    t0 = time.time()
    while time.time() - t0 < timeout_s:
        st = run_cli("status", pid)
        if st.get("ok") and st.get("scene", {}).get("pending_steps", 0) == 0:
            return st
        time.sleep(0.03)
    return run_cli("status", pid)


def psnr_pil(img_a, img_b):
    h = ImageChops.difference(img_a, img_b).histogram()
    sq = sum(h[c * 256 + v] * v * v for c in range(3) for v in range(256))
    n = sum(h)
    mse = sq / max(n, 1)
    return 99.0 if mse <= 1e-9 else 10.0 * math.log10(65025.0 / mse)


def seam_ratio_pil(tile_img, ref_img, tile_w=16, tile_h=16):
    diff = ImageChops.difference(tile_img, ref_img)
    w, h = diff.size
    buf = diff.tobytes()
    b_sum = b_cnt = i_sum = i_cnt = 0
    stride = w * 3
    for y in range(tile_h, h, tile_h):
        row_off = y * stride
        for x in range(tile_w, w):
            idx = row_off + x * 3
            b_sum += buf[idx] + buf[idx + 1] + buf[idx + 2]
            b_cnt += 3
    for y in range(tile_h + tile_h // 2, h, tile_h):
        row_off = y * stride
        for x in range(tile_w + tile_w // 2, w, tile_w):
            idx = row_off + x * 3
            i_sum += buf[idx] + buf[idx + 1] + buf[idx + 2]
            i_cnt += 3
    for y in range(tile_h, h, 2):
        row_off = y * stride
        for x in range(tile_w, w, tile_w):
            idx = row_off + x * 3
            b_sum += buf[idx] + buf[idx + 1] + buf[idx + 2]
            b_cnt += 3
    b_mae = b_sum / max(b_cnt, 1)
    i_mae = i_sum / max(i_cnt, 1)
    return b_mae / max(i_mae, 1e-4)


def sample_gpu_timing(pid, scenario, hz, dt_us, budget_pct, cache_reuse, load_pct, load_kind="ray_bw", settle_s=1.2):
    run_cli("resume", pid)
    run_cli("set", pid, "pacer", "unlocked")
    run_cli("set", pid, "vsync", "off")
    run_cli("set", pid, "governor", "off")
    run_cli("set", pid, "async_present", "off")
    run_cli("set", pid, "overlay", "off")
    run_cli("set", pid, "tile_grid", "off")
    run_cli("set", pid, "scenario", scenario)
    run_cli("set", pid, "cache_reuse", "on" if cache_reuse else "off")
    run_cli("set", pid, "coarse_blur", "off")
    run_cli("set", pid, "budget", str(budget_pct))
    run_cli("set", pid, "fixed_dt_us", str(dt_us))
    run_cli("set", pid, "load_kind", load_kind)
    run_cli("set", pid, "load_pct", str(load_pct))
    if load_pct > 0:
        for _ in range(50):
            st = run_cli("status", pid)
            if st.get("ok") and not st["load"]["calibrating"]:
                break
            time.sleep(0.1)
    time.sleep(settle_s)
    samples = []
    for _ in range(12):
        st = run_cli("status", pid)
        if st.get("ok"):
            g = st["gpu_us"]
            t = st["tile_uarch"]
            tot = g["feeder"] + g["queue"] + g["execute"] + g["present"]
            samples.append({
                "f": g["feeder"],
                "q": g["queue"],
                "e": g["execute"],
                "p": g["present"],
                "tot": tot,
                "shaded": t["shaded"],
                "cached": t["cached"],
                "dirty_px": t["dirty_pixels"],
                "amp": t["invalidation_amp"],
                "age": t["mean_cache_age"],
            })
        time.sleep(0.06)
    samples.sort(key=lambda x: x["tot"])
    med = samples[len(samples) // 2]
    med["ms_per_sec"] = round((med["tot"] * hz) / 1000.0, 2)
    med["fixed_ms_per_sec"] = round(((med["f"] + med["q"] + med["p"]) * hz) / 1000.0, 2)
    med["exec_ms_per_sec"] = round((med["e"] * hz) / 1000.0, 2)
    return med


def main():
    proc = subprocess.Popen([str(APP_EXE)])
    pid = proc.pid
    try:
        for _ in range(40):
            time.sleep(0.2)
            if run_cli("status", pid).get("ok"):
                break

        results = {
            "wall_clock_timestamp_us": 749880,
            "iso_shading_tiles_per_sec": 69120,
            "exp_a_iso_shading_quality": [],
            "exp_b_gpu_scaling": [],
            "exp_c_true_iso_compute_100pct_raybw": [],
            "exp_d_live_pacing": [],
        }

        freqs = [
            {"hz": 60, "dt_us": 16664, "steps": 45, "iso_shade_budget": 32},
            {"hz": 120, "dt_us": 8332, "steps": 90, "iso_shade_budget": 16},
            {"hz": 240, "dt_us": 4166, "steps": 180, "iso_shade_budget": 8},
            {"hz": 480, "dt_us": 2083, "steps": 360, "iso_shade_budget": 4},
        ]

        scenarios = [
            ("pan_right", "off", (640, 0, 1280, 720), (0, 0, 640, 720)),
            ("full_motion_4d", "off", (640, 0, 1280, 720), (0, 0, 640, 720)),
            ("full_motion_4d", "on", (640, 0, 1280, 720), (0, 0, 640, 720)),
            ("forward_foe", "off", (420, 220, 860, 500), (0, 0, 320, 720)),
            ("dynamic_light", "off", (640, 0, 1280, 720), (0, 0, 640, 720)),
            ("slow_object", "off", (0, 0, 1280, 720), (0, 0, 1280, 720)),
        ]

        print("=== EXP A: ISO-SHADING QUALITY SWEEP (69,120 tiles/sec @ t=0.749880s) ===")
        run_cli("set", pid, "pacer", "unlocked")
        run_cli("set", pid, "vsync", "off")
        run_cli("set", pid, "governor", "off")
        run_cli("set", pid, "async_present", "off")
        run_cli("set", pid, "overlay", "off")
        run_cli("set", pid, "tile_grid", "off")
        run_cli("set", pid, "load_pct", "0")
        run_cli("set", pid, "tile_shape", "16x16")
        run_cli("pause", pid)

        tag = 700
        ref_cache = {}
        for scen, blur, box_lead, box_trail in scenarios:
            if scen not in ref_cache:
                ppm = CAP_DIR / f"capture_{tag}.ppm"
                if ppm.exists():
                    ppm.unlink()
                run_cli("set", pid, "scenario", scen)
                run_cli("set", pid, "fixed_dt_us", "8332")
                run_cli("set", pid, "cache_reuse", "off")
                run_cli("set", pid, "coarse_blur", "off")
                run_cli("set", pid, "budget", "100")
                run_cli("reset", pid)
                run_cli("step", pid, "90")
                wait_steps_done(pid)
                run_cli("capture", pid, tag)
                ref_cache[scen] = wait_for_capture(tag)
                tag += 1

            ref_img = ref_cache[scen]
            for f in freqs:
                ppm = CAP_DIR / f"capture_{tag}.ppm"
                if ppm.exists():
                    ppm.unlink()
                run_cli("set", pid, "scenario", scen)
                run_cli("set", pid, "fixed_dt_us", str(f["dt_us"]))
                run_cli("set", pid, "cache_reuse", "on")
                run_cli("set", pid, "coarse_blur", blur)
                run_cli("set", pid, "budget", str(f["iso_shade_budget"]))
                run_cli("reset", pid)
                run_cli("step", pid, str(f["steps"]))
                st = wait_steps_done(pid)
                run_cli("capture", pid, tag)
                img = wait_for_capture(tag)
                tag += 1

                w_psnr = psnr_pil(img, ref_img)
                l_psnr = psnr_pil(img.crop(box_lead), ref_img.crop(box_lead))
                t_psnr = psnr_pil(img.crop(box_trail), ref_img.crop(box_trail))
                seam = seam_ratio_pil(img, ref_img)
                row = {
                    "scenario": scen,
                    "blur": blur,
                    "hz": f["hz"],
                    "budget_pct": f["iso_shade_budget"],
                    "whole_psnr": round(w_psnr, 2),
                    "lead_psnr": round(l_psnr, 2),
                    "trail_psnr": round(t_psnr, 2),
                    "seam_ratio": round(seam, 3),
                }
                results["exp_a_iso_shading_quality"].append(row)
                print(f"{scen:14s} blur={blur:3s} {f['hz']:3d}Hz ({f['iso_shade_budget']:2d}%) | whole={w_psnr:5.2f} dB  lead={l_psnr:5.2f} dB  trail={t_psnr:5.2f} dB | seam={seam:.3f}x")

        print("\n=== EXP B: TOTAL GPU UTILIZATION (ms/sec) AT 0% PBR vs 100% RAY_BW ===")
        for load_pct in (0, 100):
            for mode_name, cache_reuse in (("fullscreen", False), ("iso_shading_4d", True)):
                for f in freqs:
                    b = f["iso_shade_budget"] if cache_reuse else 100
                    med = sample_gpu_timing(pid, "full_motion_4d", f["hz"], f["dt_us"], b, cache_reuse, load_pct, "ray_bw")
                    row = {"load_pct": load_pct, "mode": mode_name, "hz": f["hz"], "budget_pct": b, **med}
                    results["exp_b_gpu_scaling"].append(row)
                    print(f"LD={load_pct:3d}% {mode_name:14s} {f['hz']:3d}Hz (B={b:3d}%) | F={med['f']:4d} Q={med['q']:2d} E={med['e']:5d} P={med['p']:3d} tot={med['tot']:5d}us | {med['ms_per_sec']:7.1f} ms/s (fixed={med['fixed_ms_per_sec']:5.1f} exec={med['exec_ms_per_sec']:6.1f}) dirty={med['dirty_px']:6d}")

        print("\n=== EXP C: TRUE ISO-TOTAL-GPU-COMPUTE (100% RAY_BW, MATCHING 120Hz TOTAL ms/s) ===")
        ref_120 = [r for r in results["exp_b_gpu_scaling"] if r["load_pct"] == 100 and r["mode"] == "iso_shading_4d" and r["hz"] == 120][0]
        target_ms_per_sec = ref_120["ms_per_sec"]
        us_per_tile = ref_120["e"] / max(ref_120["shaded"], 1)
        print(f"Target Total GPU Compute = {target_ms_per_sec:.1f} ms/s ({target_ms_per_sec/10.0:.1f}% GPU), E_per_tile = {us_per_tile:.2f} us/tile")

        run_cli("set", pid, "load_kind", "ray_bw")
        run_cli("set", pid, "load_pct", "100")
        for f in freqs:
            b_row = [r for r in results["exp_b_gpu_scaling"] if r["load_pct"] == 100 and r["mode"] == "iso_shading_4d" and r["hz"] == f["hz"]][0]
            rem_ms_s = max(0.0, target_ms_per_sec - b_row["fixed_ms_per_sec"])
            rem_us_per_refresh = (rem_ms_s * 1000.0) / f["hz"]
            iso_tiles = int(rem_us_per_refresh / max(us_per_tile, 0.01))
            iso_budget_pct = max(1, min(100, int(round(100.0 * iso_tiles / 3600.0))))
            med = sample_gpu_timing(pid, "full_motion_4d", f["hz"], f["dt_us"], iso_budget_pct, True, 100, "ray_bw", settle_s=0.9)

            run_cli("pause", pid)
            run_cli("set", pid, "load_pct", "0")
            ppm = CAP_DIR / f"capture_{tag}.ppm"
            if ppm.exists():
                ppm.unlink()
            run_cli("set", pid, "scenario", "full_motion_4d")
            run_cli("set", pid, "fixed_dt_us", str(f["dt_us"]))
            run_cli("set", pid, "cache_reuse", "on")
            run_cli("set", pid, "coarse_blur", "off")
            run_cli("set", pid, "budget", str(iso_budget_pct))
            run_cli("reset", pid)
            run_cli("step", pid, str(f["steps"]))
            wait_steps_done(pid)
            run_cli("capture", pid, tag)
            img = wait_for_capture(tag)
            tag += 1
            ref_img = ref_cache["full_motion_4d"]
            w_psnr = psnr_pil(img, ref_img)
            l_psnr = psnr_pil(img.crop((640, 0, 1280, 720)), ref_img.crop((640, 0, 1280, 720)))

            row = {
                "hz": f["hz"],
                "iso_compute_budget_pct": iso_budget_pct,
                "measured_ms_per_sec": med["ms_per_sec"],
                "fixed_ms_per_sec": med["fixed_ms_per_sec"],
                "exec_ms_per_sec": med["exec_ms_per_sec"],
                "whole_psnr": round(w_psnr, 2),
                "lead_psnr": round(l_psnr, 2),
            }
            results["exp_c_true_iso_compute_100pct_raybw"].append(row)
            print(f"ISO-GPU {f['hz']:3d}Hz | budget={iso_budget_pct:2d}% | GPU={med['ms_per_sec']:6.1f} ms/s (fix={med['fixed_ms_per_sec']:5.1f} exec={med['exec_ms_per_sec']:5.1f}) | 4D whole={w_psnr:5.2f} dB lead={l_psnr:5.2f} dB")

        print("\n=== EXP D: LIVE REAL-TIME PACING AT 60 / 120 / 240 / 480 Hz (0% PBR, ISO-SHADING) ===")
        run_cli("resume", pid)
        run_cli("set", pid, "load_pct", "0")
        run_cli("set", pid, "fixed_dt_us", "0")
        run_cli("set", pid, "pacer", "deadline")
        run_cli("set", pid, "vsync", "off")
        run_cli("set", pid, "scenario", "full_motion_4d")
        run_cli("set", pid, "cache_reuse", "on")
        for f in freqs:
            run_cli("set", pid, "target_fps", str(f["hz"]))
            run_cli("set", pid, "budget", str(f["iso_shade_budget"]))
            time.sleep(1.5)
            st0 = run_cli("status", pid)
            time.sleep(1.5)
            st1 = run_cli("status", pid)
            fps = 1000000.0 / max(st1["smoothed_present_interval_us"], 1)
            d_miss = st1["missed_deadlines"] - st0["missed_deadlines"]
            d_pres = st1["present_count"] - st0["present_count"]
            row = {
                "target_hz": f["hz"],
                "budget_pct": f["iso_shade_budget"],
                "achieved_fps": round(fps, 1),
                "interval_us": st1["smoothed_present_interval_us"],
                "presents_in_1_5s": d_pres,
                "missed_in_1_5s": d_miss,
            }
            results["exp_d_live_pacing"].append(row)
            print(f"LIVE {f['hz']:3d}Hz (B={f['iso_shade_budget']:2d}%) | achieved={fps:5.1f} FPS ({st1['smoothed_present_interval_us']} us) | presents={d_pres} missed={d_miss}")

        OUT_JSON.write_text(json.dumps(results, indent=2), encoding="utf-8")
        print(f"\nWROTE {OUT_JSON}")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()


if __name__ == "__main__":
    main()
