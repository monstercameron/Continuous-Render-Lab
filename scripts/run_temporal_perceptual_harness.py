import json
import math
import os
import subprocess
import time
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLI = os.path.join(ROOT, "build", "Release", "continuous_render_cli.exe")
CAP_DIR = os.path.join(ROOT, "build", "Release", "captures")
OUT_JSON = os.path.join(ROOT, "benchmarks", "temporal_perceptual_v120.json")
os.makedirs(os.path.dirname(OUT_JSON), exist_ok=True)
_TAG = 8500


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


def step_and_capture_image(pid, steps):
    global _TAG
    tag = _TAG
    _TAG += 1
    ppm = os.path.join(CAP_DIR, f"capture_{tag}.ppm")
    if os.path.exists(ppm):
        os.remove(ppm)
    cli("step_capture", pid, steps, tag)
    deadline = time.time() + 20.0
    while time.time() < deadline:
        if os.path.exists(ppm) and os.path.getsize(ppm) >= 1280 * 720 * 3:
            time.sleep(0.02)
            return Image.open(ppm).convert("RGB")
        time.sleep(0.02)
    raise RuntimeError(f"Timed out waiting for capture_{tag}.ppm")


def rgb_to_luma(img):
    return img.convert("L").tobytes(), img.size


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
    la, (w, h) = rgb_to_luma(img_a)
    lb, _ = rgb_to_luma(img_b)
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
            ma = sa / n
            mb = sb / n
            va = max(0.0, sa2 / n - ma * ma)
            vb = max(0.0, sb2 / n - mb * mb)
            cov = sab / n - ma * mb
            num = (2.0 * ma * mb + c1) * (2.0 * cov + c2)
            den = (ma * ma + mb * mb + c1) * (va + vb + c2)
            ssim_sum += num / max(den, 1e-9)
            blocks += 1
    return ssim_sum / max(1, blocks)


def compute_temporal_flicker_tpsnr(ref_prev, ref_cur, tst_prev, tst_cur):
    rp, (w, h) = rgb_to_luma(ref_prev)
    rc, _ = rgb_to_luma(ref_cur)
    tp, _ = rgb_to_luma(tst_prev)
    tc, _ = rgb_to_luma(tst_cur)
    sq = 0.0
    cnt = 0
    for y in range(0, h, 2):
        off = y * w
        for x in range(0, w, 2):
            idx = off + x
            rd = rc[idx] - rp[idx]
            td = tc[idx] - tp[idx]
            e = td - rd
            sq += e * e
            cnt += 1
    mse = sq / max(1, cnt)
    tpsnr = 99.0 if mse < 1e-9 else 10.0 * math.log10((255.0 * 255.0) / mse)
    rms = math.sqrt(mse)
    return tpsnr, rms


def compute_seam_excess(ref_img, tst_img):
    w, h = ref_img.size
    rb = ref_img.tobytes()
    tb = tst_img.tobytes()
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
    return seam - rseam


def compute_hf_contrast_split(img):
    # Compare high-frequency horizontal gradient energy on trailing (left 35%) vs leading (right 35%)
    la, (w, h) = rgb_to_luma(img)
    left_end = int(w * 0.35)
    right_start = int(w * 0.65)
    l_sum = r_sum = 0.0
    l_cnt = r_cnt = 0
    for y in range(2, h - 2, 2):
        off = y * w
        for x in range(2, left_end, 2):
            l_sum += abs(la[off + x] - la[off + x - 1])
            l_cnt += 1
        for x in range(right_start, w - 2, 2):
            r_sum += abs(la[off + x] - la[off + x - 1])
            r_cnt += 1
    return l_sum / max(1, l_cnt), r_sum / max(1, r_cnt)


def capture_sequence(pid, scene, scenario, warmup_steps, n_frames, cfg):
    cli("pause", pid)
    configure(
        pid, scene=scene, scenario=scenario, overlay="off", view="final", tile_grid="off",
        async_present="off", governor="off", load_pct=0, stress=0, fixed_dt_us=8333,
        target_fps=120, pacer="unlocked", leading_edge="on",
        per_tile_pub="on", pixel_budget="on", time_anchor="on", persistent_sched="on",
        scene_density="standard", half_res_baseline="off",
        **cfg
    )
    cli("reset", pid)
    frames = []
    first_step = warmup_steps + 1
    frames.append(step_and_capture_image(pid, first_step))
    for _ in range(1, n_frames):
        frames.append(step_and_capture_image(pid, 1))
    return frames


def evaluate_sequence(pid, scene, scenario, warmup_steps, n_frames, test_cfg):
    ref_frames = capture_sequence(pid, scene, scenario, warmup_steps, n_frames,
                                  {"tile_shape": "16x16", "tile_budget": 100, "cache_reuse": "off", "coarse_blur": "off"})
    tst_frames = capture_sequence(pid, scene, scenario, warmup_steps, n_frames, test_cfg)
    psnrs, ssims, seams, tpsnrs, flick_rms = [], [], [], [], []
    for i in range(n_frames):
        psnrs.append(compute_psnr(ref_frames[i], tst_frames[i]))
        ssims.append(compute_ssim(ref_frames[i], tst_frames[i]))
        seams.append(compute_seam_excess(ref_frames[i], tst_frames[i]))
        if i > 0:
            tp, fr = compute_temporal_flicker_tpsnr(ref_frames[i - 1], ref_frames[i], tst_frames[i - 1], tst_frames[i])
            tpsnrs.append(tp)
            flick_rms.append(fr)
    psnrs_sorted = sorted(psnrs)
    ssims_sorted = sorted(ssims)
    p5_idx = max(0, int(len(psnrs_sorted) * 0.05))
    return {
        "frames": n_frames,
        "psnr_mean_db": round(sum(psnrs) / len(psnrs), 2),
        "psnr_p5_db": round(psnrs_sorted[p5_idx], 2),
        "ssim_mean": round(sum(ssims) / len(ssims), 4),
        "ssim_p5": round(ssims_sorted[p5_idx], 4),
        "temporal_tpsnr_mean_db": round(sum(tpsnrs) / max(1, len(tpsnrs)), 2),
        "temporal_flicker_rms": round(sum(flick_rms) / max(1, len(flick_rms)), 2),
        "seam_excess_mean": round(sum(seams) / len(seams), 4),
        "seam_excess_max": round(max(seams), 4),
    }


def main():
    pid = start_app()
    report = {"sequences": {}, "recovery_curves": {}, "motion_blur_contrast": {}}
    try:
        # 1. Multi-frame temporal quality sequences (12 consecutive frames @ 120Hz)
        cases = [
            ("range_pan_18pct_blur_off", "range", "pan_right", 36, 12,
             {"tile_shape": "16x16", "tile_budget": 18, "cache_reuse": "on", "coarse_blur": "off"}),
            ("range_foe_18pct_blur_off", "range", "forward_foe", 36, 12,
             {"tile_shape": "16x16", "tile_budget": 18, "cache_reuse": "on", "coarse_blur": "off"}),
            ("corridor_pan_18pct_blur_off", "corridor", "pan_right", 36, 12,
             {"tile_shape": "16x16", "tile_budget": 18, "cache_reuse": "on", "coarse_blur": "off"}),
            ("corridor_slow_sphere_18pct", "corridor", "slow_object", 48, 12,
             {"tile_shape": "16x16", "tile_budget": 18, "cache_reuse": "on", "coarse_blur": "off"}),
        ]
        for label, scene, scen, warm, n_f, cfg in cases:
            report["sequences"][label] = evaluate_sequence(pid, scene, scen, warm, n_f, cfg)

        # 2. Discontinuity / cold-start recovery curve (frames t+1, t+2, t+4, t+6, t+8)
        for scene, scen in (("range", "manual"), ("corridor", "slow_object")):
            ref_seq = capture_sequence(pid, scene, scen, 0, 8,
                                       {"tile_shape": "16x16", "tile_budget": 100, "cache_reuse": "off", "coarse_blur": "off"})
            tst_seq = capture_sequence(pid, scene, scen, 0, 8,
                                       {"tile_shape": "16x16", "tile_budget": 18, "cache_reuse": "on", "coarse_blur": "off"})
            curve = {}
            for idx in (0, 1, 3, 5, 7):
                curve[f"t+{idx+1}"] = {
                    "psnr_db": round(compute_psnr(ref_seq[idx], tst_seq[idx]), 2),
                    "ssim": round(compute_ssim(ref_seq[idx], tst_seq[idx]), 4),
                }
            report["recovery_curves"][f"{scene}_{scen}"] = curve

        # 3. Leading vs Trailing high-frequency contrast attenuation (blur=on vs blur=off)
        for scene in ("range", "corridor"):
            f_off = capture_sequence(pid, scene, "pan_right", 44, 1,
                                     {"tile_shape": "16x16", "tile_budget": 18, "cache_reuse": "on", "coarse_blur": "off"})[0]
            f_on = capture_sequence(pid, scene, "pan_right", 44, 1,
                                    {"tile_shape": "16x16", "tile_budget": 18, "cache_reuse": "on", "coarse_blur": "on"})[0]
            tr_off, ld_off = compute_hf_contrast_split(f_off)
            tr_on, ld_on = compute_hf_contrast_split(f_on)
            report["motion_blur_contrast"][scene] = {
                "trailing_hf_blur_off": round(tr_off, 2),
                "trailing_hf_blur_on": round(tr_on, 2),
                "trailing_attenuation_pct": round(100.0 * (1.0 - tr_on / max(tr_off, 1e-4)), 1),
                "leading_hf_blur_off": round(ld_off, 2),
                "leading_hf_blur_on": round(ld_on, 2),
                "leading_attenuation_pct": round(100.0 * (1.0 - ld_on / max(ld_off, 1e-4)), 1),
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
