# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy>=1.26", "pillow>=10", "OpenEXR>=3.2"]
# ///
"""UE と Zen のトーンマップ前の光を比べる(Docs/Design/UeSceneComparison.md §4.3 中立モード)。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/UeSceneExport/compare_lighting.py \\
        --ue <ue_neutral/<camera>> --zen <zen_neutral/<camera>> --out <review/<camera>>

- UE: SceneCapture の SCS_SCENE_COLOR_HDR(EXR・線形。露出は中立モードの固定 EV で掛かっている前提)。
- Zen: 表示モード 9(SceneColorHDR = 露出を掛けて 0..1 に切り、sRGB の 8bit)→ 線形へ戻す。1 以上は切れているので比較から除く。
- 露出の定義の違いは「全体の 1 つの倍率」として、両方が切れていない幾何の画素の比の中央値で求めて報告する(EV の差)。
  その倍率で揃えたあとの log2 輝度の差(EV)と色度の差を、幾何(UE のベースカラーが 0 でない)と空に分けて出す。
出力: lighting_side.png(UE | Zen(倍率で揃えた後)| 輝度差: 赤 = Zen が明るい・青 = 暗い)と lighting_metrics.json
"""

import argparse
import json
import os

import numpy as np
import OpenEXR
from PIL import Image


def read_exr(path):
    with OpenEXR.File(path) as f:
        ch = f.channels()
        px = ch["RGBA"].pixels if "RGBA" in ch else (ch["RGB"].pixels if "RGB" in ch else np.stack([ch[c].pixels for c in "RGB"], -1))
    return np.asarray(px, dtype=np.float32)[..., :3]


def srgb_to_linear(x):
    return np.where(x <= 0.04045, x / 12.92, ((x + 0.055) / 1.055) ** 2.4)


def linear_to_srgb(x):
    x = np.clip(x, 0.0, 1.0)
    return np.where(x <= 0.0031308, x * 12.92, 1.055 * np.power(x, 1 / 2.4) - 0.055)


def lum(x):
    return x[..., 0] * 0.2126 + x[..., 1] * 0.7152 + x[..., 2] * 0.0722


def stats(values):
    if values.size == 0:
        return None
    return {"mean": float(values.mean()), "p05": float(np.percentile(values, 5)), "median": float(np.median(values)),
            "p95": float(np.percentile(values, 95)), "share_abs_over_1ev": float((np.abs(values) > 1.0).mean())}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ue", required=True)
    ap.add_argument("--zen", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)

    ue = read_exr(os.path.join(args.ue, "scene_color_hdr"))
    ue_geo = read_exr(os.path.join(args.ue, "base_color")).sum(-1) > 1e-4
    zen_srgb = np.asarray(Image.open(os.path.join(args.zen, "scene_hdr.png")).convert("RGB"), dtype=np.float32) / 255.0
    zen = srgb_to_linear(zen_srgb)

    ue_l, zen_l = lum(ue), lum(zen)
    usable = (zen_srgb.max(-1) < 0.98) & (zen_l > 2e-3) & (ue_l > 1e-6)
    geo = usable & ue_geo
    scale = float(np.median(ue_l[geo] / zen_l[geo])) if geo.any() else float("nan")
    zen_scaled = zen * scale
    dev = np.log2(np.maximum(lum(zen_scaled), 1e-6) / np.maximum(ue_l, 1e-6))

    def chroma(x):
        s = x.sum(-1, keepdims=True)
        return x / np.maximum(s, 1e-6)

    cdiff = np.abs(chroma(zen_scaled) - chroma(ue)).sum(-1)
    metrics = {"exposure_scale_ue_over_zen": scale, "exposure_offset_ev": float(np.log2(scale)) if scale > 0 else None,
               "usable_share": float(usable.mean()),
               "geometry": {"luminance_ev": stats(dev[geo]), "chroma_l1": stats(cdiff[geo])},
               "sky": {"luminance_ev": stats(dev[usable & ~ue_geo]), "chroma_l1": stats(cdiff[usable & ~ue_geo])}}

    disp = lambda x: linear_to_srgb(x / max(np.percentile(lum(ue)[ue_geo], 95), 1e-6) * 0.8)
    heat = np.zeros_like(ue)
    t = np.clip(dev / 2.0, -1, 1) * usable
    heat[..., 0] = np.clip(t, 0, 1)
    heat[..., 2] = np.clip(-t, 0, 1)
    h, w, _ = ue.shape
    sheet = Image.new("RGB", (w * 3, h))
    for i, img in enumerate((disp(ue), disp(zen_scaled), heat)):
        sheet.paste(Image.fromarray((np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8)), (i * w, 0))
    sheet.save(os.path.join(args.out, "lighting_side.png"))
    for name in ("direct_only", "indirect_only", "lit"):
        src = os.path.join(args.zen, name + ".png")
        if os.path.exists(src):
            metrics.setdefault("zen_layers", []).append(name)
    with open(os.path.join(args.out, "lighting_metrics.json"), "w", encoding="utf-8") as f:
        json.dump(metrics, f, ensure_ascii=False, indent=1)
    print(json.dumps(metrics, ensure_ascii=False))


if __name__ == "__main__":
    main()
