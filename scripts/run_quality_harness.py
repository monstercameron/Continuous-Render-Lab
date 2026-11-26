import json
import math
import subprocess
import sys
import time
from pathlib import Path

from PIL import Image, ImageChops

LAB_DIR = Path(r"C:\Users\mreca\Desktop\Continuous Render Lab")
CLI_EXE = LAB_DIR / "build" / "Release" / "continuous_render_cli.exe"
CAP_DIR = LAB_DIR / "build" / "Release" / "captures"
OUT_JSON = LAB_DIR / "scripts" / "quality_harness_results.json"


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


def wait_for_capture(tag, timeout_s=6.0):
    ppm = CAP_DIR / f"capture_{tag}.ppm"
    t0 = time.time()
    while time.time() - t0 < timeout_s:
        if ppm.exists() and ppm.stat().st_size > 100000:
            time.sleep(0.05)
            return ppm
        time.sleep(0.02)
    raise RuntimeError(f"Capture {tag} timed out")


def mse_pil(img_a, img_b):
    diff = ImageChops.difference(img_a, img_b)
    hist = diff.histogram()
    total_sq = 0
    total_n = 0
    for ch in range(3):
        base = ch * 256
        for v in range(256):
            c = hist[base + v]
            if c:
                total_sq += c * v * v
                total_n += c
    return total_sq / max(total_n, 1)


def psnr_pil(img_a, img_b):
    m = mse_pil(img_a, img_b)
    if m <= 1e-9:
        return 99.0
    return 10.0 * math.log10((255.0 * 255.0) / m)


def seam_ratio_pil(tile_img, ref_img, tile_w=16, tile_h=16):
    diff = ImageChops.difference(tile_img, ref_img)
    w, h = diff.size
    buf = diff.tobytes()
    b_sum = 0
    b_cnt = 0
    i_sum = 0
    i_cnt = 0
    half_x = tile_w // 2
    half_y = tile_h // 2
    stride = w * 3
    for y in range(tile_h, h, tile_h):
        row_off = y * stride
        for x in range(tile_w, w):
            idx = row_off + x * 3
            b_sum += buf[idx] + buf[idx + 1] + buf[idx + 2]
            b_cnt += 3
    for y in range(tile_h + half_y, h, tile_h):
        row_off = y * stride
        for x in range(tile_w + half_x, w, tile_w):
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
    return b_mae / max(i_mae, 1e-4), b_mae, i_mae


def capture_pair(pid, scenario, steps, tag_base, budget=18, tile_shape="16x16", coarse_blur="on", lead_region="right"):
    for p in (CAP_DIR / f"capture_{tag_base}.ppm", CAP_DIR / f"capture_{tag_base+1}.ppm"):
        if p.exists():
            p.unlink()

    run_cli("set", pid, "tile_shape", tile_shape)
    run_cli("set", pid, "scenario", scenario)
    run_cli("set", pid, "cache_reuse", "off")
    run_cli("set", pid, "coarse_blur", "off")
    run_cli("set", pid, "budget", "100")
    run_cli("reset", pid)
    run_cli("step", pid, steps)
    run_cli("capture", pid, tag_base)
    ref_path = wait_for_capture(tag_base)
    ref_st = run_cli("status", pid)

    run_cli("set", pid, "cache_reuse", "on")
    run_cli("set", pid, "coarse_blur", coarse_blur)
    run_cli("set", pid, "budget", str(budget))
    run_cli("reset", pid)
    run_cli("step", pid, steps)
    run_cli("capture", pid, tag_base + 1)
    tile_path = wait_for_capture(tag_base + 1)
    tile_st = run_cli("status", pid)

    ref_img = Image.open(ref_path).convert("RGB")
    tile_img = Image.open(tile_path).convert("RGB")
    w, h = ref_img.size

    whole_psnr = psnr_pil(tile_img, ref_img)
    if lead_region == "right":
        lead_box = (int(w * 0.62), 0, w, h)
        trail_box = (0, 0, int(w * 0.35), h)
        lead_psnr = psnr_pil(tile_img.crop(lead_box), ref_img.crop(lead_box))
        trail_psnr = psnr_pil(tile_img.crop(trail_box), ref_img.crop(trail_box))
    elif lead_region == "center_foe":
        c_box = (int(w * 0.25), int(h * 0.25), int(w * 0.75), int(h * 0.75))
        e_box = (0, 0, int(w * 0.20), h)
        lead_psnr = psnr_pil(tile_img.crop(c_box), ref_img.crop(c_box))
        trail_psnr = psnr_pil(tile_img.crop(e_box), ref_img.crop(e_box))
    else:
        lead_psnr = whole_psnr
        trail_psnr = whole_psnr

    tw = int(tile_shape.split("x")[0])
    th = int(tile_shape.split("x")[1])
    s_ratio, b_err, i_err = seam_ratio_pil(tile_img, ref_img, tw, th)
    return {
        "scenario": scenario,
        "tile_shape": tile_shape,
        "budget_pct": budget,
        "coarse_blur": coarse_blur,
        "steps": steps,
        "whole_psnr_db": round(whole_psnr, 2),
        "lead_psnr_db": round(lead_psnr, 2),
        "trail_psnr_db": round(trail_psnr, 2),
        "seam_ratio": round(s_ratio, 3),
        "border_mae": round(b_err, 3),
        "interior_mae": round(i_err, 3),
        "tile_shaded": tile_st["tile_uarch"]["shaded"],
        "tile_total": tile_st["tile_uarch"]["total"],
        "tile_cached": tile_st["tile_uarch"]["cached"],
        "ref_gpu_us": sum(ref_st["gpu_us"].values()),
        "tile_gpu_us": sum(tile_st["gpu_us"].values()),
    }


def main():
    st = run_cli("start")
    if not st.get("ok"):
        print("Failed to start:", st)
        return 1
    pid = st["pid"]
    try:
        time.sleep(0.7)
        run_cli("set", pid, "overlay", "off")
        run_cli("set", pid, "tile_grid", "off")
        run_cli("set", pid, "pbr", "on")
        run_cli("set", pid, "light_inval", "on")
        run_cli("set", pid, "governor", "off")
        run_cli("set", pid, "fixed_dt_us", "8333")
        run_cli("pause", pid)
        time.sleep(0.15)

        cases = [
            ("slow_object", 60, 500, 18, "16x16", "on", "whole"),
            ("dynamic_light", 90, 510, 18, "16x16", "on", "whole"),
            ("pan_right", 45, 520, 18, "16x16", "on", "right"),
            ("pan_right", 45, 530, 18, "16x16", "off", "right"),
            ("full_motion_4d", 100, 540, 18, "16x16", "on", "right"),
            ("full_motion_4d", 100, 550, 18, "16x16", "off", "right"),
            ("forward_foe", 110, 560, 18, "16x16", "on", "center_foe"),
            ("forward_foe", 110, 570, 18, "16x16", "off", "center_foe"),
        ]
        results = []
        for sc, steps, tag, b, sh, blur, reg in cases:
            r = capture_pair(pid, sc, steps, tag, b, sh, blur, reg)
            results.append(r)
            print(
                f"{r['scenario']:15s} blur={r['coarse_blur']:3s} | "
                f"PSNR whole={r['whole_psnr_db']:5.2f} dB  lead={r['lead_psnr_db']:5.2f} dB  trail={r['trail_psnr_db']:5.2f} dB | "
                f"seam={r['seam_ratio']:.3f}x (b={r['border_mae']:.2f} i={r['interior_mae']:.2f}) | "
                f"shaded={r['tile_shaded']}/{r['tile_total']}"
            )

        OUT_JSON.write_text(json.dumps({"results": results}, indent=2), encoding="utf-8")
        print("WROTE", OUT_JSON)
    finally:
        run_cli("stop", pid)
    return 0


if __name__ == "__main__":
    sys.exit(main())
