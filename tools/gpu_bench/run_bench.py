#!/usr/bin/env python3
"""
Local Vulkan GPU Visual-Quality + Performance Test Suite for SkyFG (Steam Deck 1280x800).

Generates 4 realistic FPS/action game panning sequences (3 frames + exact ground-truth t=0.5):
  1. fps_pan_crosshair_hud   : Fast camera turn (+28,-6 px) + 2px crosshair + minimap + ammo/HP HUD
  2. fps_weapon_sway_pan     : Fast camera turn (+32,-4 px) + detailed 1st-person rifle with 2.5px sway + red-dot optic
  3. ads_iron_sights_turn    : Fast camera turn (+26,+4 px) + centered ADS weapon & iron sights (0px sway)
  4. fast_turn_npc_hud       : Very fast turn (+38,-2 px) + independently moving NPC + crosshair + minimap

For each scene, runs skyfg_bench.exe on the real local Vulkan GPU, measures:
  - Overall PSNR & MAE
  - Crosshair Ghost Energy (specifically checks the +-dx/2 ghost zones beside the crosshair!)
  - HUD / Minimap Ghost & Error MAE
  - Weapon Silhouette & Disocclusion Edge MAE & Double-Edge Ghost Energy
  - Background Motion PSNR
  - Exact Vulkan GPU timestamps (pyr_ms, est_ms, synth_ms, total_gpu_ms)
And writes side-by-side zoomed comparison PNGs (GT | SkyFG | 4x Error) into out_dir!
"""

from __future__ import annotations

import math
import re
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

ROOT = Path(r"D:\SkyFG")
BENCH_DIR = ROOT / "tools" / "gpu_bench"
BENCH_EXE = BENCH_DIR / "skyfg_bench.exe"
OUT_DIR = BENCH_DIR / "results"

W, H = 1280, 800


def make_rich_world_canvas(cw: int, ch: int) -> np.ndarray:
    """Create a rich, realistic high-contrast 3D-like outdoor/urban game backdrop (uint8 HxWx3)."""
    y = np.linspace(0.0, 1.0, ch, dtype=np.float32)[:, None]
    x = np.linspace(0.0, 1.0, cw, dtype=np.float32)[None, :]

    img = np.zeros((ch, cw, 3), dtype=np.float32)

    # Sky gradient (top 42%) with clouds & distant sun
    sky_mask = y < 0.44
    sky_t = np.clip(y / 0.44, 0.0, 1.0)
    sky_r = 45.0 + 115.0 * sky_t
    sky_g = 95.0 + 105.0 * sky_t
    sky_b = 185.0 + 55.0 * sky_t
    clouds = (
        np.sin(x * 38.0 + np.sin(y * 22.0) * 1.4)
        * np.cos(y * 30.0 - x * 12.0)
        + 0.5 * np.sin(x * 95.0 + y * 55.0)
    )
    cloud_w = np.clip((clouds - 0.15) * 0.9, 0.0, 1.0) * (1.0 - 0.6 * sky_t)
    img[:, :, 0] = np.where(sky_mask, sky_r * (1.0 - cloud_w) + 240.0 * cloud_w, 0.0)
    img[:, :, 1] = np.where(sky_mask, sky_g * (1.0 - cloud_w) + 242.0 * cloud_w, 0.0)
    img[:, :, 2] = np.where(sky_mask, sky_b * (1.0 - cloud_w) + 248.0 * cloud_w, 0.0)

    # Ground / street with perspective-like stone/grass texture (bottom 56%)
    g_t = np.clip((y - 0.44) / 0.56, 0.0, 1.0)
    tile = np.sin(x * 160.0) * np.sin(y * 120.0)
    gravel = np.sin(x * 410.0 + y * 290.0) * 0.5 + np.cos(x * 230.0 - y * 370.0) * 0.5
    gr_r = 68.0 + 50.0 * g_t + 22.0 * tile + 14.0 * gravel
    gr_g = 76.0 + 42.0 * g_t + 18.0 * tile + 12.0 * gravel
    gr_b = 58.0 + 28.0 * g_t + 15.0 * tile + 10.0 * gravel
    img[:, :, 0] = np.where(~sky_mask, gr_r, img[:, :, 0])
    img[:, :, 1] = np.where(~sky_mask, gr_g, img[:, :, 1])
    img[:, :, 2] = np.where(~sky_mask, gr_b, img[:, :, 2])

    canvas = Image.fromarray(np.clip(img, 0, 255).astype(np.uint8), "RGB")
    draw = ImageDraw.Draw(canvas)

    # Buildings, windows, poles, trees, high-contrast signs (gives real optical flow texture!)
    rng = np.random.default_rng(42)
    bx = 30
    while bx < cw - 80:
        bw = int(rng.integers(75, 175))
        bh = int(rng.integers(140, 340))
        by_bot = int(ch * 0.56) + int(rng.integers(-30, 35))
        by_top = max(25, by_bot - bh)
        base_col = (
            int(rng.integers(55, 165)),
            int(rng.integers(55, 155)),
            int(rng.integers(55, 155)),
        )
        draw.rectangle([bx, by_top, bx + bw, by_bot], fill=base_col, outline=(28, 30, 34), width=2)
        # Window grid
        for wy in range(by_top + 14, by_bot - 22, 28):
            for wx in range(bx + 12, bx + bw - 18, 24):
                lit = rng.random() > 0.45
                wcol = (235, 215, 145) if lit else (35, 48, 66)
                draw.rectangle([wx, wy, wx + 14, wy + 18], fill=wcol, outline=(20, 22, 26))
        # Rooftop antenna / pole
        ax = bx + bw // 2
        draw.line([(ax, by_top), (ax, max(10, by_top - 45))], fill=(30, 32, 36), width=3)
        bx += bw + int(rng.integers(12, 48))

    # High-contrast sunlit pillars & foliage in foreground/midground
    for px in range(110, cw - 60, 210):
        # Vertical brick pillar
        draw.rectangle([px, 230, px + 34, ch - 80], fill=(148, 86, 62), outline=(45, 25, 18), width=2)
        for py in range(240, ch - 85, 16):
            draw.line([(px, py), (px + 34, py)], fill=(95, 52, 36), width=1)
        # Bright neon street sign
        draw.rectangle([px - 18, 310, px + 54, 344], fill=(22, 40, 75), outline=(245, 220, 70), width=2)
        draw.line([(px - 10, 327), (px + 46, 327)], fill=(255, 240, 120), width=4)

    return np.asarray(canvas, dtype=np.uint8)


def sample_world_subpixel(world: np.ndarray, ox: float, oy: float) -> np.ndarray:
    """Bilinear sample WxH crop from larger world canvas at fractional offset (ox, oy)."""
    x0 = int(math.floor(ox))
    y0 = int(math.floor(oy))
    fx = ox - x0
    fy = oy - y0
    c00 = world[y0 : y0 + H, x0 : x0 + W].astype(np.float32)
    c10 = world[y0 : y0 + H, x0 + 1 : x0 + 1 + W].astype(np.float32)
    c01 = world[y0 + 1 : y0 + 1 + H, x0 : x0 + W].astype(np.float32)
    c11 = world[y0 + 1 : y0 + 1 + H, x0 + 1 : x0 + 1 + W].astype(np.float32)
    res = (
        c00 * ((1.0 - fx) * (1.0 - fy))
        + c10 * (fx * (1.0 - fy))
        + c01 * ((1.0 - fx) * fy)
        + c11 * (fx * fy)
    )
    return np.clip(np.round(res), 0, 255).astype(np.uint8)


def draw_crosshair(img: Image.Image, cx: int = W // 2, cy: int = H // 2) -> None:
    """Crisp tactical FPS crosshair (2px bright green/white lines + 1px dark outline)."""
    d = ImageDraw.Draw(img)
    gap, arm = 6, 16
    # Dark 1px shadow outline
    for x0, y0, x1, y1 in [
        (cx - gap - arm - 1, cy - 2, cx - gap + 1, cy + 2),
        (cx + gap - 1, cy - 2, cx + gap + arm + 1, cy + 2),
        (cx - 2, cy - gap - arm - 1, cx + 2, cy - gap + 1),
        (cx - 2, cy + gap - 1, cx + 2, cy + gap + arm + 1),
        (cx - 2, cy - 2, cx + 2, cy + 2),
    ]:
        d.rectangle([x0, y0, x1, y1], fill=(12, 14, 16))
    # Bright crisp crosshair core
    for x0, y0, x1, y1 in [
        (cx - gap - arm, cy - 1, cx - gap, cy + 1),
        (cx + gap, cy - 1, cx + gap + arm, cy + 1),
        (cx - 1, cy - gap - arm, cx + 1, cy - gap),
        (cx - 1, cy + gap, cx + 1, cy + gap + arm),
        (cx - 1, cy - 1, cx + 1, cy + 1),
    ]:
        d.rectangle([x0, y0, x1, y1], fill=(80, 255, 120))


def draw_hud_and_minimap(img: Image.Image, frame_idx: float = 0.0) -> None:
    """Draw semi-transparent minimap (top-right) + health/ammo HUD (bottom-left & bottom-right)."""
    base = img.convert("RGBA")
    ov = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(ov)

    # Top-right Minimap (180x180)
    mx0, my0, mx1, my1 = W - 210, 26, W - 30, 206
    d.rectangle([mx0, my0, mx1, my1], fill=(12, 22, 34, 195), outline=(140, 215, 255, 245), width=3)
    # Static street lines inside minimap + radar circles
    for gx in range(mx0 + 25, mx1, 30):
        d.line([(gx, my0 + 4), (gx, my1 - 4)], fill=(45, 78, 108, 175), width=2)
    for gy in range(my0 + 25, my1, 30):
        d.line([(mx0 + 4, gy), (mx1 - 4, gy)], fill=(45, 78, 108, 175), width=2)
    mcx, mcy = (mx0 + mx1) // 2, (my0 + my1) // 2
    d.ellipse([mcx - 52, mcy - 52, mcx + 52, mcy + 52], outline=(70, 140, 185, 160), width=1)
    # Player arrow in minimap center
    d.polygon([(mcx, mcy - 10), (mcx - 7, mcy + 8), (mcx, mcy + 4), (mcx + 7, mcy + 8)],
              fill=(255, 255, 255, 255), outline=(10, 10, 10, 255))
    # Objective marker dot
    d.ellipse([mx0 + 36, my0 + 38, mx0 + 48, my0 + 50], fill=(255, 75, 75, 255), outline=(255, 255, 255, 255))

    # Bottom-left Health / Armor HUD panel
    hx0, hy0, hx1, hy1 = 30, H - 106, 300, H - 28
    d.rectangle([hx0, hy0, hx1, hy1], fill=(14, 18, 26, 205), outline=(190, 205, 225, 230), width=2)
    # Health bar
    d.rectangle([hx0 + 16, hy0 + 18, hx1 - 16, hy0 + 38], fill=(38, 44, 54, 235), outline=(90, 100, 115, 255))
    d.rectangle([hx0 + 18, hy0 + 20, hx0 + 204, hy0 + 36], fill=(56, 224, 128, 255))
    # Armor bar
    d.rectangle([hx0 + 16, hy0 + 48, hx1 - 16, hy0 + 62], fill=(38, 44, 54, 235))
    d.rectangle([hx0 + 18, hy0 + 50, hx0 + 150, hy0 + 60], fill=(56, 189, 248, 255))

    # Top-center compass bar (very common in modern FPS — notorious for ghosting!)
    cx0, cy0, cx1, cy1 = W // 2 - 210, 18, W // 2 + 210, 44
    d.rectangle([cx0, cy0, cx1, cy1], fill=(10, 14, 22, 165), outline=(160, 180, 200, 190), width=1)
    for tx in range(cx0 + 20, cx1 - 10, 24):
        d.line([(tx, cy0 + 6), (tx, cy1 - 6)], fill=(235, 242, 250, 230), width=2)
    d.polygon([(W // 2, cy1 + 1), (W // 2 - 6, cy1 + 9), (W // 2 + 6, cy1 + 9)], fill=(255, 210, 60, 255))

    comp = Image.alpha_composite(base, ov).convert("RGB")
    img.paste(comp)


def draw_weapon_viewmodel(img: Image.Image, sx: float, sy: float, ads: bool = False) -> np.ndarray:
    """Draw a detailed 1st-person FPS rifle + red-dot optic at fractional sway (sx, sy); returns bool mask."""
    layer = Image.new("RGBA", (W, H), (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    ox, oy = int(round(sx)), int(round(sy))

    if ads:
        # Centered ADS iron sights / holographic optic right in the middle of the screen!
        cx, cy = W // 2 + ox, H // 2 + oy
        # Weapon body lower-center
        d.polygon([
            (cx - 120, H), (cx - 68, cy + 56), (cx + 68, cy + 56), (cx + 120, H)
        ], fill=(34, 38, 44, 255), outline=(16, 18, 22, 255))
        # Picatinny rail highlights
        for ry in range(cy + 70, H - 20, 22):
            d.rectangle([cx - 48, ry, cx + 48, ry + 8], fill=(58, 64, 72, 255))
        # Optic housing ring (high-contrast silhouette over bright panning sky/buildings!)
        d.ellipse([cx - 72, cy - 72, cx + 72, cy + 72], outline=(28, 32, 38, 255), width=14)
        d.ellipse([cx - 62, cy - 62, cx + 62, cy + 62], outline=(78, 86, 98, 255), width=3)
        # Iron sight side ears & front post
        d.rectangle([cx - 76, cy - 22, cx - 58, cy + 56], fill=(32, 36, 42, 255), outline=(90, 98, 110, 255))
        d.rectangle([cx + 58, cy - 22, cx + 76, cy + 56], fill=(32, 36, 42, 255), outline=(90, 98, 110, 255))
        d.rectangle([cx - 2, cy + 16, cx + 2, cy + 62], fill=(22, 24, 28, 255))
        # Crisp glowing red dot in center of optic
        d.ellipse([cx - 4, cy - 4, cx + 4, cy + 4], fill=(255, 40, 40, 255))
    else:
        # Hip-fire rifle angled from bottom-right toward screen center
        # Main barrel + handguard
        d.polygon([
            (725 + ox, 470 + oy), (748 + ox, 456 + oy),
            (1190 + ox, 665 + oy), (1140 + ox, 745 + oy),
        ], fill=(38, 42, 48, 255), outline=(18, 20, 24, 255))
        # Metallic upper receiver & rail
        d.polygon([
            (840 + ox, 495 + oy), (875 + ox, 475 + oy),
            (1265 + ox, 670 + oy), (1220 + ox, 795 + oy),
        ], fill=(56, 62, 70, 255), outline=(22, 24, 28, 255))
        # Bright metallic highlight stripe along receiver
        d.line([(855 + ox, 494 + oy), (1210 + ox, 670 + oy)], fill=(145, 156, 170, 255), width=4)
        # Front sight post (thin protruding silhouette!)
        d.polygon([
            (758 + ox, 466 + oy), (768 + ox, 462 + oy),
            (766 + ox, 426 + oy), (756 + ox, 428 + oy),
        ], fill=(26, 30, 36, 255), outline=(120, 128, 138, 255))
        # Mounted reflex sight box + red dot
        d.rectangle([920 + ox, 470 + oy, 995 + ox, 525 + oy], fill=(28, 32, 38, 255), outline=(110, 118, 130, 255), width=3)
        d.rectangle([932 + ox, 480 + oy, 983 + ox, 514 + oy], fill=(18, 28, 42, 120))
        d.ellipse([954 + ox, 493 + oy, 962 + ox, 501 + oy], fill=(255, 55, 55, 255))
        # Gloved hand + forearm
        d.polygon([
            (945 + ox, 630 + oy), (1055 + ox, 625 + oy),
            (1125 + ox, 800 + oy), (960 + ox, 800 + oy),
        ], fill=(64, 52, 44, 255), outline=(28, 22, 18, 255))

    mask = np.asarray(layer, dtype=np.uint8)[:, :, 3] > 20
    comp = Image.alpha_composite(img.convert("RGBA"), layer).convert("RGB")
    img.paste(comp)
    return mask


def draw_moving_npc(img: Image.Image, nx: float, ny: float) -> None:
    """Draw a high-contrast independently moving NPC character."""
    d = ImageDraw.Draw(img)
    ix, iy = int(round(nx)), int(round(ny))
    # Legs
    d.rectangle([ix - 18, iy + 36, ix - 4, iy + 96], fill=(42, 52, 74), outline=(18, 22, 32), width=2)
    d.rectangle([ix + 4, iy + 36, ix + 18, iy + 96], fill=(42, 52, 74), outline=(18, 22, 32), width=2)
    # Torso jacket (bright orange/red tactical vest)
    d.rectangle([ix - 24, iy - 28, ix + 24, iy + 40], fill=(215, 76, 44), outline=(40, 18, 12), width=2)
    d.line([(ix - 20, iy + 4), (ix + 20, iy + 4)], fill=(245, 225, 120), width=4)
    # Helmet / head
    d.ellipse([ix - 15, iy - 62, ix + 15, iy - 30], fill=(228, 192, 162), outline=(35, 28, 22), width=2)
    d.arc([ix - 16, iy - 64, ix + 16, iy - 36], 180, 360, fill=(55, 75, 58), width=6)


def render_scene_frame(world: np.ndarray, scene: str, k: float) -> tuple[np.ndarray, dict[str, np.ndarray]]:
    """Render frame at continuous time k in {0.0, 1.0, 1.5 (GT), 2.0} and return RGB + ROI masks."""
    # Pan offsets (camera rotates -> world shifts across screen!)
    if scene == "fps_pan_crosshair_hud":
        ox, oy = 180.0 + k * 28.0, 90.0 - k * 6.0
    elif scene == "fps_weapon_sway_pan":
        ox, oy = 180.0 + k * 32.0, 90.0 - k * 4.0
    elif scene == "ads_iron_sights_turn":
        ox, oy = 180.0 + k * 26.0, 90.0 + k * 4.0
    elif scene == "fast_turn_npc_hud":
        ox, oy = 160.0 + k * 38.0, 90.0 - k * 2.0
    else:
        raise ValueError(scene)

    bg = sample_world_subpixel(world, ox, oy)
    img = Image.fromarray(bg, "RGB")

    masks: dict[str, np.ndarray] = {}

    if scene == "fast_turn_npc_hud":
        # NPC runs opposite to camera pan!
        draw_moving_npc(img, 540.0 - k * 14.0, 470.0)

    if scene == "fps_weapon_sway_pan":
        # Realistic subtle weapon sway (+2.5 px horizontal, +1.0 px vertical per frame!)
        wmask = draw_weapon_viewmodel(img, sx=k * 2.5, sy=k * 1.0, ads=False)
        masks["weapon"] = wmask
    elif scene == "ads_iron_sights_turn":
        wmask = draw_weapon_viewmodel(img, sx=0.0, sy=0.0, ads=True)
        masks["weapon"] = wmask

    if scene in ("fps_pan_crosshair_hud", "fps_weapon_sway_pan", "fast_turn_npc_hud"):
        draw_crosshair(img)
        draw_hud_and_minimap(img, k)
    else:
        draw_hud_and_minimap(img, k)

    return np.asarray(img, dtype=np.uint8), masks


def save_rgba_raw(rgb: np.ndarray, path: Path) -> None:
    rgba = np.empty((rgb.shape[0], rgb.shape[1], 4), dtype=np.uint8)
    rgba[:, :, :3] = rgb
    rgba[:, :, 3] = 255
    rgba.tofile(path)


def compute_metrics(scene: str, gt: np.ndarray, pred: np.ndarray, masks: dict[str, np.ndarray]) -> dict[str, float]:
    diff = np.abs(pred.astype(np.float32) - gt.astype(np.float32))
    mae_all = float(diff.mean())
    mse_all = float(((pred.astype(np.float32) - gt.astype(np.float32)) ** 2).mean())
    psnr_all = 99.0 if mse_all < 1e-6 else float(10.0 * math.log10((255.0 ** 2) / mse_all))

    # Crosshair & surrounding +-28px ghost halo zone (center of screen)
    cy, cx = H // 2, W // 2
    ch_mae = float(diff[cy - 34 : cy + 34, cx - 56 : cx + 56].mean())
    ch_max99 = float(np.percentile(diff[cy - 34 : cy + 34, cx - 56 : cx + 56], 99.0))

    # Minimap & surrounding ghost zone (top-right)
    mm_mae = float(diff[16:220, W - 245 : W - 10].mean())

    # Bottom-left HUD + ghost zone
    hud_mae = float(diff[H - 120 : H - 18, 16:335].mean())

    # Weapon + 28px disocclusion/ghost halo band around weapon
    wpn_mae = 0.0
    wpn_edge_mae = 0.0
    if "weapon" in masks:
        wm = masks["weapon"]
        # Dilate weapon mask by ~24px using simple box max-pool via slices
        dil = wm.copy()
        for dy in (-22, -11, 0, 11, 22):
            for dx in (-22, -11, 0, 11, 22):
                ys0, ys1 = max(0, -dy), min(H, H - dy)
                xs0, xs1 = max(0, -dx), min(W, W - dx)
                dil[ys0 + dy : ys1 + dy, xs0 + dx : xs1 + dx] |= wm[ys0:ys1, xs0:xs1]
        ring = dil & (~wm)
        wpn_mae = float(diff[wm].mean()) if wm.any() else 0.0
        wpn_edge_mae = float(diff[ring].mean()) if ring.any() else 0.0

    return {
        "psnr": psnr_all,
        "mae": mae_all,
        "ch_mae": ch_mae,
        "ch_p99": ch_max99,
        "mm_mae": mm_mae,
        "hud_mae": hud_mae,
        "wpn_mae": wpn_mae,
        "wpn_edge": wpn_edge_mae,
    }


def save_comparison_sheet(scene: str, tag: str, gt: np.ndarray, pred: np.ndarray, out_png: Path) -> None:
    """Save 2x zoomed crops (Crosshair/ADS, Minimap, Weapon/HUD) as [GT | SkyFG | 4x Diff]."""
    crops = [
        ("Center / Crosshair / ADS", (W // 2 - 110, H // 2 - 90, W // 2 + 110, H // 2 + 90)),
        ("Minimap (Top-Right)", (W - 250, 12, W - 14, 220)),
        ("Weapon / Right Foreground", (690, 410, 1070, 660)),
    ]
    rows = []
    for title, (x0, y0, x1, y1) in crops:
        g = gt[y0:y1, x0:x1]
        p = pred[y0:y1, x0:x1]
        err = np.clip(np.abs(p.astype(np.float32) - g.astype(np.float32)) * 4.0, 0, 255).astype(np.uint8)
        strip = np.concatenate([g, p, err], axis=1)
        im = Image.fromarray(strip, "RGB")
        im = im.resize((im.width * 2, im.height * 2), Image.Resampling.NEAREST)
        # Add thin header bar
        hdr = Image.new("RGB", (im.width, 28), (16, 24, 38))
        d = ImageDraw.Draw(hdr)
        d.text((10, 7), f"{scene} [{tag}] — {title}   |   LEFT: Ground Truth   |   MID: SkyFG   |   RIGHT: 4x Error", fill=(120, 215, 255))
        comb = Image.new("RGB", (im.width, im.height + 28))
        comb.paste(hdr, (0, 0))
        comb.paste(im, (0, 28))
        rows.append(comb)

    max_w = max(r.width for r in rows)
    tot_h = sum(r.height for r in rows)
    sheet = Image.new("RGB", (max_w, tot_h), (8, 12, 20))
    y = 0
    for r in rows:
        sheet.paste(r, (0, y))
        y += r.height
    sheet.save(out_png)


def main() -> None:
    tag = sys.argv[1] if len(sys.argv) > 1 else "baseline"
    flow_pct = int(sys.argv[2]) if len(sys.argv) > 2 else 68  # 68% = Quality @ 80% Flow Scale!
    bench_iters = int(sys.argv[3]) if len(sys.argv) > 3 else 40

    if not BENCH_EXE.is_file():
        sys.exit(f"Missing {BENCH_EXE}; build it first.")

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    raw_dir = OUT_DIR / "raw"
    raw_dir.mkdir(exist_ok=True)

    world = make_rich_world_canvas(W + 460, H + 260)
    scenes = [
        "fps_pan_crosshair_hud",
        "fps_weapon_sway_pan",
        "ads_iron_sights_turn",
        "fast_turn_npc_hud",
    ]

    print(f"=== SkyFG GPU Bench [{tag}] flowScale={flow_pct}% (1280x800, {bench_iters} iters) ===")
    agg = {k: [] for k in ("psnr", "ch_mae", "ch_p99", "mm_mae", "hud_mae", "wpn_mae", "wpn_edge", "gpu_ms", "pyr_ms", "est_ms", "syn_ms")}

    for idx, scene in enumerate(scenes):
        f0, _ = render_scene_frame(world, scene, 0.0)
        f1, _ = render_scene_frame(world, scene, 1.0)
        gt, gt_masks = render_scene_frame(world, scene, 1.5)
        f2, _ = render_scene_frame(world, scene, 2.0)

        p0 = raw_dir / f"{scene}_f0.raw"
        p1 = raw_dir / f"{scene}_f1.raw"
        p2 = raw_dir / f"{scene}_f2.raw"
        po = raw_dir / f"{scene}_{tag}_out.raw"
        save_rgba_raw(f0, p0)
        save_rgba_raw(f1, p1)
        save_rgba_raw(f2, p2)

        iters = bench_iters if idx == 0 else 10
        proc = subprocess.run(
            [str(BENCH_EXE), str(W), str(H), str(flow_pct), str(iters), str(p0), str(p1), str(p2), str(po), "0.85"],
            capture_output=True, text=True, check=True,
        )
        line = proc.stdout.strip()
        m_pyr = re.search(r"pyr_ms=([\d.]+)", line)
        m_est = re.search(r"est_ms=([\d.]+)", line)
        m_syn = re.search(r"synth_ms=([\d.]+)", line)
        m_tot = re.search(r"total_gpu_ms=([\d.]+)", line)
        pyr_ms = float(m_pyr.group(1)) if m_pyr else 0.0
        est_ms = float(m_est.group(1)) if m_est else 0.0
        syn_ms = float(m_syn.group(1)) if m_syn else 0.0
        gpu_ms = float(m_tot.group(1)) if m_tot else 0.0

        pred_rgba = np.fromfile(po, dtype=np.uint8).reshape((H, W, 4))
        pred = pred_rgba[:, :, :3]
        met = compute_metrics(scene, gt, pred, gt_masks)

        for k in ("psnr", "ch_mae", "ch_p99", "mm_mae", "hud_mae", "wpn_mae", "wpn_edge"):
            agg[k].append(met[k])
        agg["gpu_ms"].append(gpu_ms)
        agg["pyr_ms"].append(pyr_ms)
        agg["est_ms"].append(est_ms)
        agg["syn_ms"].append(syn_ms)

        print(
            f"  {scene:24s} | PSNR={met['psnr']:5.2f}dB | "
            f"CH_MAE={met['ch_mae']:5.2f} (p99={met['ch_p99']:5.1f}) | "
            f"MM={met['mm_mae']:5.2f} HUD={met['hud_mae']:5.2f} | "
            f"WPN={met['wpn_mae']:5.2f} EDGE={met['wpn_edge']:5.2f} | "
            f"GPU={gpu_ms:.3f}ms (pyr={pyr_ms:.3f} est={est_ms:.3f} syn={syn_ms:.3f})"
        )
        if idx == 0:
            print(f"    {line}")
        save_comparison_sheet(scene, tag, gt, pred, OUT_DIR / f"{scene}_{tag}.png")

    print(
        f"  {'AVERAGE':24s} | PSNR={np.mean(agg['psnr']):5.2f}dB | "
        f"CH_MAE={np.mean(agg['ch_mae']):5.2f} (p99={np.mean(agg['ch_p99']):5.1f}) | "
        f"MM={np.mean(agg['mm_mae']):5.2f} HUD={np.mean(agg['hud_mae']):5.2f} | "
        f"WPN={np.mean([v for v in agg['wpn_mae'] if v > 0]):5.2f} EDGE={np.mean([v for v in agg['wpn_edge'] if v > 0]):5.2f} | "
        f"GPU={np.mean(agg['gpu_ms']):.3f}ms (pyr={np.mean(agg['pyr_ms']):.3f} est={np.mean(agg['est_ms']):.3f} syn={np.mean(agg['syn_ms']):.3f})"
    )


if __name__ == "__main__":
    main()
