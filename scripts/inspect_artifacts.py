import argparse
import json
import math
import os
import subprocess
import time
from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLI = os.path.join(ROOT, "build", "Release", "continuous_render_cli.exe")
CAP_DIR = os.path.join(ROOT, "build", "Release", "captures")
DEFAULT_OUT = os.path.join(ROOT, "captures", "artifact_scan")
_NEXT_TAG = 9101


def run_cli(*args):
    cp = subprocess.run([CLI, *map(str, args)], capture_output=True, text=True)
    out = cp.stdout.strip()
    if not out:
        raise RuntimeError(f"Empty CLI output for {args}: stderr={cp.stderr}")
    data = json.loads(out)
    if not data.get("ok"):
        raise RuntimeError(f"CLI failed for {args}: {data}")
    return data


def start_app():
    subprocess.run(
        ["powershell", "-Command", "Stop-Process -Name continuous_render_lab -Force -ErrorAction SilentlyContinue"],
        capture_output=True,
    )
    time.sleep(0.3)
    pid = run_cli("start")["pid"]
    for _ in range(100):
        time.sleep(0.1)
        try:
            st = run_cli("status", pid)
            if st.get("running") and st.get("present_count", 0) >= 5:
                return pid
        except Exception:
            pass
    raise RuntimeError("App did not become ready")


def configure(pid, **kwargs):
    for k, v in kwargs.items():
        run_cli("set", pid, k, str(v))


def capture_png(pid, png_path):
    global _NEXT_TAG
    tag = _NEXT_TAG
    _NEXT_TAG += 1
    ppm_path = os.path.join(CAP_DIR, f"capture_{tag}.ppm")
    if os.path.exists(ppm_path):
        os.remove(ppm_path)
    run_cli("capture", pid, tag)
    deadline = time.time() + 15.0
    while time.time() < deadline:
        if os.path.exists(ppm_path) and os.path.getsize(ppm_path) >= 1280 * 720 * 3:
            time.sleep(0.04)
            Image.open(ppm_path).convert("RGB").save(png_path)
            return png_path
        time.sleep(0.04)
    raise RuntimeError(f"Timed out waiting for capture_{tag}.ppm")


def analyze_pair(ref_path, test_path, label, out_dir):
    ref_img = Image.open(ref_path).convert("RGB")
    tst_img = Image.open(test_path).convert("RGB")
    w, h = ref_img.size
    rb = ref_img.tobytes()
    tb = tst_img.tobytes()

    tx_n, ty_n = w // 16, h // 16
    tile_stats = []
    total_sq = 0.0
    for ty in range(ty_n):
        for tx in range(tx_n):
            sq = 0.0
            mx = 0
            for dy in range(16):
                row_off = ((ty * 16 + dy) * w + tx * 16) * 3
                for dx in range(16 * 3):
                    d = abs(rb[row_off + dx] - tb[row_off + dx])
                    sq += d * d
                    if d > mx:
                        mx = d
            total_sq += sq
            tile_stats.append((math.sqrt(sq / (16 * 16 * 3)), mx, tx, ty))

    mse = total_sq / (w * h * 3)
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
    seam_ratio = (b_sum / max(1, b_cnt)) / max(1e-6, i_sum / max(1, i_cnt))
    ref_seam_ratio = (rb_sum / max(1, b_cnt)) / max(1e-6, ri_sum / max(1, i_cnt))

    tile_stats.sort(reverse=True)
    top5 = tile_stats[:5]

    strip = Image.new("RGB", (3 * 192 + 24, 3 * 212 + 12), (18, 20, 26))
    draw = ImageDraw.Draw(strip)
    for row_i, (rmse, mx, tx, ty) in enumerate(top5[:3]):
        cx = max(0, min(w - 48, tx * 16 - 16))
        cy = max(0, min(h - 48, ty * 16 - 16))
        crop_t = tst_img.crop((cx, cy, cx + 48, cy + 48))
        crop_r = ref_img.crop((cx, cy, cx + 48, cy + 48))
        diff = Image.new("RGB", (48, 48))
        dp, tp, rp = diff.load(), crop_t.load(), crop_r.load()
        for yy in range(48):
            for xx in range(48):
                r0, g0, b0 = tp[xx, yy]
                r1, g1, b1 = rp[xx, yy]
                dp[xx, yy] = (
                    min(255, abs(r0 - r1) * 6),
                    min(255, abs(g0 - g1) * 6),
                    min(255, abs(b0 - b1) * 6),
                )
        y_off = row_i * 212 + 22
        strip.paste(crop_t.resize((192, 192), Image.Resampling.NEAREST), (4, y_off))
        strip.paste(crop_r.resize((192, 192), Image.Resampling.NEAREST), (204, y_off))
        strip.paste(diff.resize((192, 192), Image.Resampling.NEAREST), (404, y_off))
        draw.text((8, y_off - 16), f"#{row_i+1} tile({tx},{ty}) rmse={rmse:.1f} max={mx} [TEST | REF | 6x DIFF]", fill=(255, 220, 120))
    zoom_path = os.path.join(out_dir, f"{label}_zoom.png")
    strip.save(zoom_path)

    return {
        "label": label,
        "psnr_db": round(psnr, 2),
        "seam_ratio": round(seam_ratio, 4),
        "ref_seam_ratio": round(ref_seam_ratio, 4),
        "seam_excess": round(seam_ratio - ref_seam_ratio, 4),
        "worst_tiles": [
            {"tx": tx, "ty": ty, "rmse": round(rmse, 2), "max_err": mx}
            for rmse, mx, tx, ty in top5
        ],
        "ref_path": ref_path,
        "test_path": test_path,
        "zoom_path": zoom_path,
    }


def run_deterministic_pair(pid, out_dir, label, scene, scenario, steps, dt_us, common_cfg, test_cfg, post_actions=None):
    run_cli("pause", pid)
    configure(
        pid, scene=scene, scenario=scenario, overlay="off", view="final", tile_grid="off",
        async_present="off", governor="off", load_pct=0, stress=0, fixed_dt_us=dt_us,
        tile_shape="16x16", tile_budget=100, coarse_blur="off", leading_edge="on",
        cache_reuse="off", per_tile_pub="off", pixel_budget="off", time_anchor="on",
        persistent_sched="on", pacer="unlocked", **common_cfg
    )
    run_cli("reset", pid)
    if post_actions:
        post_actions(pid)
    else:
        run_cli("step", pid, steps)
    ref_path = capture_png(pid, os.path.join(out_dir, f"{label}_ref.png"))

    configure(pid, cache_reuse="on", **test_cfg)
    run_cli("reset", pid)
    if post_actions:
        post_actions(pid)
    else:
        run_cli("step", pid, steps)
    tst_path = capture_png(pid, os.path.join(out_dir, f"{label}_test.png"))
    st = run_cli("status", pid)

    metrics = analyze_pair(ref_path, tst_path, label, out_dir)
    metrics["status"] = {
        "anchor_vram_bytes": st["anchor_vram_bytes"],
        "mid_paint_published_tiles": st["mid_paint_published_tiles"],
        "gpu_us": st["gpu_us"],
        "tile_uarch": st["tile_uarch"],
    }
    return metrics


def build_scenarios():
    v110 = {
        "tile_budget": 18, "coarse_blur": "off", "per_tile_pub": "on",
        "pixel_budget": "on", "time_anchor": "on", "persistent_sched": "on",
    }

    def fire_ads_actions(pid):
        run_cli("step", pid, 20)
        time.sleep(0.15)
        run_cli("ads", pid, "on")
        run_cli("step", pid, 14)
        time.sleep(0.15)
        run_cli("fire", pid)
        run_cli("step", pid, 12)
        time.sleep(0.15)
        run_cli("fire", pid)
        run_cli("step", pid, 6)

    return [
        ("range_idle", "det", ("range", "manual", 30, 8333, {"target_fps": 120}, v110, None)),
        ("range_pan_blur_off", "det", ("range", "pan_right", 45, 8333, {"target_fps": 120}, v110, None)),
        ("range_pan_blur_on", "det", ("range", "pan_right", 45, 8333, {"target_fps": 120}, {**v110, "coarse_blur": "on"}, None)),
        ("range_foe", "det", ("range", "forward_foe", 45, 8333, {"target_fps": 120}, v110, None)),
        ("range_16x16h_pxbudget", "det", ("range", "pan_right", 45, 8333, {"target_fps": 120}, {**v110, "tile_shape": "16x16h"}, None)),
        ("range_480hz_pan", "det", ("range", "pan_right", 160, 2083, {"target_fps": 480}, {**v110, "tile_shape": "16x16h", "tile_budget": 4}, None)),
        ("range_rapidfire_ads", "det", ("range", "manual", 0, 8333, {"target_fps": 120}, v110, fire_ads_actions)),
        ("corridor_pan_blur_off", "det", ("corridor", "pan_right", 45, 8333, {"target_fps": 120}, v110, None)),
        ("corridor_slow_sphere", "det", ("corridor", "slow_object", 60, 8333, {"target_fps": 120}, v110, None)),
        ("corridor_dyn_light", "det", ("corridor", "dynamic_light", 60, 8333, {"target_fps": 120}, v110, None)),
        ("range_async_midslice", "live", "range"),
        ("corridor_async_midslice", "live", "corridor"),
    ]


def main():
    parser = argparse.ArgumentParser(description="Capture and inspect 4D Continuous Tile uArch renders for visual artifacts.")
    parser.add_argument("--out", default=DEFAULT_OUT, help="Output directory for PNGs, 4x zoom diff strips, and JSON summary.")
    parser.add_argument("--only", default="", help="Comma-separated scenario labels to run (default: all).")
    parser.add_argument("--list", action="store_true", help="List available scenario labels and exit.")
    args = parser.parse_args()

    scenarios = build_scenarios()
    if args.list:
        for label, kind, _ in scenarios:
            print(f"{label} ({kind})")
        return

    selected = {s.strip() for s in args.only.split(",") if s.strip()} if args.only else None
    os.makedirs(args.out, exist_ok=True)

    pid = start_app()
    results = []
    try:
        for label, kind, payload in scenarios:
            if selected and label not in selected:
                continue
            if kind == "det":
                scene, scen, steps, dt_us, common_cfg, test_cfg, post_fn = payload
                res = run_deterministic_pair(pid, args.out, label, scene, scen, steps, dt_us, common_cfg, test_cfg, post_fn)
                if label == "range_rapidfire_ads":
                    run_cli("ads", pid, "off")
                results.append(res)
                print(f"[{label}] PSNR={res['psnr_db']:.2f} dB | seam_excess={res['seam_excess']:+.4f} | top1={res['worst_tiles'][0]} | zoom={res['zoom_path']}")
            else:
                scene_name = payload
                configure(
                    pid, scene=scene_name, scenario="full_motion_4d", overlay="off", view="final",
                    tile_grid="off", async_present="off", per_tile_pub="on", pixel_budget="on",
                    time_anchor="on", persistent_sched="on", governor="off", tile_shape="16x16",
                    tile_budget=35, coarse_blur="on", load_kind="ray_bw", load_pct=0, stress=0,
                    fixed_dt_us=0, target_fps=120, pacer="deadline"
                )
                run_cli("reset", pid)
                run_cli("resume", pid)
                run_cli("calibrate", pid)
                for _ in range(100):
                    time.sleep(0.1)
                    sc = run_cli("status", pid)
                    if sc["load"]["calibrated"] and not sc["load"]["calibrating"]:
                        break
                configure(pid, async_present="on", per_tile_pub="on", load_pct=220)
                time.sleep(1.5)
                st = run_cli("status", pid)
                p_out = capture_png(pid, os.path.join(args.out, f"{label}.png"))
                res = {
                    "label": label,
                    "live_capture": p_out,
                    "status": {
                        "anchor_vram_bytes": st["anchor_vram_bytes"],
                        "mid_paint_published_tiles": st["mid_paint_published_tiles"],
                        "async_scanout": st["async_scanout"],
                        "gpu_us": st["gpu_us"],
                        "tile_uarch": st["tile_uarch"],
                    },
                }
                results.append(res)
                print(f"[{label}] paint_hz={st['async_scanout']['paint_hz']} | mid_pub={st['mid_paint_published_tiles']} | png={p_out}")

        summary_path = os.path.join(args.out, "scan_summary.json")
        with open(summary_path, "w") as f:
            json.dump(results, f, indent=2)
        print(f"Summary written to: {summary_path}")
    finally:
        try:
            run_cli("stop", pid)
        except Exception:
            pass


if __name__ == "__main__":
    main()
