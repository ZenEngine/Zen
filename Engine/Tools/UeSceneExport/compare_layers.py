# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy>=1.26", "pillow>=10", "OpenEXR>=3.2"]
# ///
"""UE と Zen の同じ視点・同じ層の画像を並べて差を出す(Docs/Design/UeSceneComparison.md §4.3)。

    Engine\\Thirdparty\\uv\\uv.exe run --script Engine/Tools/UeSceneExport/compare_layers.py \\
        --ue <ue/<camera>> --zen <zen/<camera>> --basis <gltf/build_report.json> --out <review/<camera>>

層ごとの読み方(どちらも「表示した値」にそろえてから比べる):
- base_color: UE = SceneCapture の線形ベースカラー(EXR)→ sRGB。Zen = viewport.viewmode 2(sRGB の 8bit)。
- world_normal: UE = ワールド法線(EXR・UE の軸)→ build_report の P で Zen の軸へ回す → *0.5+0.5。Zen = viewmode 3。
- lit: UE の最終画像と Zen の最終画像を並べるだけ(数値は露出・トーンマップが揃ってから)。
出力: <layer>_side.png(UE | Zen | 差)と metrics.json。差の数値は「両方に幾何がある画素」だけで取る(空 = ベースカラーが 0 の画素は除く)。
"""

import argparse
import json
import os

import numpy as np
import OpenEXR
from PIL import Image


def read_exr(path):
    with OpenEXR.File(path) as f:
        channels = f.channels()
        if "RGBA" in channels:
            rgba = channels["RGBA"].pixels
        elif "RGB" in channels:
            rgba = channels["RGB"].pixels
        else:
            rgba = np.stack([channels[c].pixels for c in ("R", "G", "B")], axis=-1)
    return np.asarray(rgba, dtype=np.float32)[..., :3]


def linear_to_srgb(x):
    x = np.clip(x, 0.0, 1.0)
    return np.where(x <= 0.0031308, x * 12.92, 1.055 * np.power(x, 1.0 / 2.4) - 0.055)


def read_png(path):
    return np.asarray(Image.open(path).convert("RGB"), dtype=np.float32) / 255.0


def to_img(x):
    return Image.fromarray((np.clip(x, 0.0, 1.0) * 255.0 + 0.5).astype(np.uint8))


def side_by_side(ue, zen, diff, path):
    h, w, _ = ue.shape
    sheet = Image.new("RGB", (w * 3, h))
    for i, img in enumerate((ue, zen, diff)):
        sheet.paste(to_img(img), (i * w, 0))
    sheet.save(path)


def heat(err, scale):
    t = np.clip(err / scale, 0.0, 1.0)
    return np.stack([t, 1.0 - np.abs(t - 0.5) * 2.0, 1.0 - t], axis=-1) * (err > 0)[..., None]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ue", required=True)
    ap.add_argument("--zen", required=True)
    ap.add_argument("--basis", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    p = np.array(json.load(open(args.basis, encoding="utf-8"))["basis"]["P"], dtype=np.float32)
    metrics = {}

    # 法線から「幾何がある画素」を決める(UE: 長さ ~1、Zen: 0.5 灰でない)
    ue_n = read_exr(os.path.join(args.ue, "world_normal"))
    ue_len = np.linalg.norm(ue_n, axis=-1)
    ue_n_zen = np.einsum("ij,hwj->hwi", p, ue_n / np.maximum(ue_len, 1e-6)[..., None])
    zen_n_img = read_png(os.path.join(args.zen, "world_normal.png"))
    zen_n = zen_n_img * 2.0 - 1.0
    zen_len = np.linalg.norm(zen_n, axis=-1)
    # 空はどちらもベースカラーが 0(UE は空にも一定の法線を書くので、法線では判定できない)
    ue_bc_linear = read_exr(os.path.join(args.ue, "base_color"))
    zen_bc_raw = read_png(os.path.join(args.zen, "base_color.png"))
    ue_geo = (ue_len > 0.5) & (ue_bc_linear.sum(axis=-1) > 1e-4)
    zen_geo = (zen_len > 0.5) & (zen_bc_raw.sum(axis=-1) > 1.5 / 255.0)
    mask = ue_geo & zen_geo
    metrics["coverage"] = {"ue": float(ue_geo.mean()), "zen": float(zen_geo.mean()), "both": float(mask.mean())}

    cosang = np.clip(np.sum(ue_n_zen * zen_n / np.maximum(zen_len, 1e-6)[..., None], axis=-1), -1.0, 1.0)
    ang = np.degrees(np.arccos(cosang)) * mask
    metrics["world_normal"] = {"mean_deg": float(ang[mask].mean()) if mask.any() else None,
                               "p95_deg": float(np.percentile(ang[mask], 95)) if mask.any() else None,
                               "share_over_30deg": float((ang[mask] > 30).mean()) if mask.any() else None}
    side_by_side(ue_n_zen * 0.5 + 0.5, zen_n_img, heat(ang, 60.0), os.path.join(args.out, "world_normal_side.png"))

    ue_bc = linear_to_srgb(ue_bc_linear)
    zen_bc = zen_bc_raw
    d = np.abs(ue_bc - zen_bc).mean(axis=-1) * mask
    metrics["base_color"] = {"mean_abs_srgb": float(d[mask].mean()) if mask.any() else None,
                             "p95_abs_srgb": float(np.percentile(d[mask], 95)) if mask.any() else None,
                             "mean_ue_srgb": [float(v) for v in ue_bc[mask].mean(axis=0)] if mask.any() else None,
                             "mean_zen_srgb": [float(v) for v in zen_bc[mask].mean(axis=0)] if mask.any() else None}
    side_by_side(ue_bc, zen_bc, heat(d, 0.25), os.path.join(args.out, "base_color_side.png"))

    if os.path.exists(os.path.join(args.zen, "lit.png")):
        ue_lit = read_png(os.path.join(args.ue, "lit.png"))
        zen_lit = read_png(os.path.join(args.zen, "lit.png"))
        side_by_side(ue_lit, zen_lit, np.zeros_like(ue_lit), os.path.join(args.out, "lit_side.png"))

    with open(os.path.join(args.out, "metrics.json"), "w", encoding="utf-8") as f:
        json.dump(metrics, f, ensure_ascii=False, indent=1)
    print(json.dumps(metrics, ensure_ascii=False))


if __name__ == "__main__":
    main()
