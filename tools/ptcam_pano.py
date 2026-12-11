#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把 ptcam 環境掃描的照片（/api/scan 產生的 P<編號>_<月日>_<時分秒> 資料夾）依雲台角度拼成一張環境圖。

  python3 ptcam_pano.py 掃描資料夾 [-o pano.jpg] [--hfov 自動|度數] [--ppd 每度幾個像素，預設 8]

做法：檔名 pXXX_tYYY.jpg 帶著雲台角度（左右＝XXX−90，左為正；俯仰＝YYY−50，上為正）。
把每張照片當成針孔相機（掃描時請開「變形校正」），投影到「經度＝左右角度、緯度＝俯仰角度」的畫布上，重疊處用離照片邊緣的距離加權混合。
鏡頭的水平視角不知道時用 --hfov auto：在幾個候選值裡挑「重疊區域最一致」的那個。
只靠角度拼接，不做影像特徵對齊；伺服機沒有位置回授，接縫處會有幾度的錯位。需要 numpy 與 Pillow。
"""
import argparse, glob, os, re, sys
import numpy as np
from PIL import Image


def load(folder):
    out = []
    for p in sorted(glob.glob(os.path.join(folder, "p*_t*.jpg"))):
        m = re.match(r"p(\d{3})_t(\d{3})\.jpg$", os.path.basename(p))
        if m:
            out.append((int(m.group(1)) - 90, int(m.group(2)) - 50, np.asarray(Image.open(p).convert("RGB"), dtype=np.float32)))
    return out


def render(imgs, hfov, ppd, yaw_max, pit_max, pit_min):
    """回傳 (加權和, 權重和, 每張各自的投影清單)。畫布左邊是左方（左右角度為正）。"""
    W, H = int(2 * yaw_max * ppd), int((pit_max - pit_min) * ppd)
    yaw = np.radians(yaw_max - (np.arange(W) + 0.5) / ppd)[None, :]
    pit = np.radians(pit_max - (np.arange(H) + 0.5) / ppd)[:, None]
    acc = np.zeros((H, W, 3), np.float32); wsum = np.zeros((H, W), np.float32); layers = []
    for pan, tilt, im in imgs:
        h, w = im.shape[:2]; f = (w / 2) / np.tan(np.radians(hfov) / 2)
        y1 = np.sin(pit) * np.ones_like(yaw); r = np.cos(pit)
        x1 = -r * np.sin(yaw - np.radians(pan)); z1 = r * np.cos(yaw - np.radians(pan))
        t = np.radians(tilt)
        y2 = y1 * np.cos(t) - z1 * np.sin(t); z2 = y1 * np.sin(t) + z1 * np.cos(t)
        with np.errstate(divide="ignore", invalid="ignore"):
            u = w / 2 + f * x1 / z2; v = h / 2 - f * y2 / z2
        ok = (z2 > 0.05) & (u >= 0) & (u < w - 1) & (v >= 0) & (v < h - 1)
        ui = np.clip(u, 0, w - 1).astype(np.int32); vi = np.clip(v, 0, h - 1).astype(np.int32)
        wt = np.minimum(np.minimum(u, w - 1 - u) / (w / 2), np.minimum(v, h - 1 - v) / (h / 2))
        wt = np.where(ok, np.clip(wt, 0, 1) ** 2 + 1e-4, 0).astype(np.float32)
        px = im[vi, ui]
        acc += px * wt[..., None]; wsum += wt; layers.append((px, wt))
    return acc, wsum, layers


def seam_error(imgs, hfov, yaw_max, pit_max, pit_min):
    acc, wsum, layers = render(imgs, hfov, 2, yaw_max, pit_max, pit_min)
    mean = acc / np.maximum(wsum, 1e-6)[..., None]; err = 0.0; n = 0.0
    cover = sum((wt > 0.02).astype(np.int32) for _, wt in layers)
    for px, wt in layers:
        m = (wt > 0.02) & (cover >= 2)
        err += float(np.abs(px[m] - mean[m]).sum()); n += float(m.sum()) * 3
    return err / max(n, 1)


def main():
    ap = argparse.ArgumentParser(description="ptcam 環境掃描拼圖")
    ap.add_argument("folder"); ap.add_argument("-o", "--out", default=""); ap.add_argument("--hfov", default="auto"); ap.add_argument("--ppd", type=float, default=8); ap.add_argument("--blend", choices=["nearest", "mix"], default="nearest", help="nearest：不混合（預設，沒有重影）；mix：加權混合")
    a = ap.parse_args()
    imgs = load(a.folder)
    if not imgs:
        sys.exit("資料夾裡沒有 pXXX_tYYY.jpg")
    pans = [p for p, _, _ in imgs]; tilts = [t for _, t, _ in imgs]
    if a.hfov == "auto":
        tries = [(seam_error(imgs, h, 150, 70, -55), h) for h in range(70, 126, 5)]
        best = min(tries)[1]
        tries = [(seam_error(imgs, h, 150, 70, -55), h) for h in range(best - 4, best + 5, 2)]
        hfov = min(tries)[1]; print("水平視角自動估計：%d°（重疊區平均差 %.1f）" % (hfov, min(tries)[0]))
    else:
        hfov = float(a.hfov)
    vfov = 2 * np.degrees(np.arctan(np.tan(np.radians(hfov) / 2) * imgs[0][2].shape[0] / imgs[0][2].shape[1]))
    yaw_max = min(179, max(abs(min(pans)), abs(max(pans))) + hfov / 2); pit_max = min(89, max(tilts) + vfov / 2); pit_min = max(-89, min(tilts) - vfov / 2)
    acc, wsum, layers = render(imgs, hfov, a.ppd, yaw_max, pit_max, pit_min)
    if a.blend == "mix":
        out = np.where(wsum[..., None] > 1e-3, acc / np.maximum(wsum, 1e-6)[..., None], 0)
    else:                                  # 每個位置只取「最靠近自己畫面中央」的那一張：不會有重影，但近處物體在接縫會斷開
        best = np.zeros(wsum.shape, np.float32); out = np.zeros(acc.shape, np.float32)
        for px, wt in layers:
            m = wt > best; out[m] = px[m]; best[m] = wt[m]
    path = a.out or os.path.join(a.folder, "pano.jpg")
    Image.fromarray(np.clip(out, 0, 255).astype(np.uint8)).save(path, quality=90)
    print("%d 張 → %s（%d×%d，左右 ±%.0f°，俯仰 %.0f°～%.0f°，垂直視角約 %.0f°）" % (len(imgs), path, out.shape[1], out.shape[0], yaw_max, pit_min, pit_max, vfov))


if __name__ == "__main__":
    main()
