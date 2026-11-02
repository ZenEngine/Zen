#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy", "pillow"]
# ///
"""UE との同画質の三角形の比(Docs/Design/MeshletCookQuality.md §64)。Zen 側 = c01_gap.py の出力、UE 側 = UE の撮影の置き場
(カメラごとの <カメラ>_refa / _refb / _m1 / _nlref の WorldNormal と、NaniteStats を文字認識した stats.json)。

同画質: UE の既定(MaxPixelsPerEdge 1)の法線の差(UE の最細 0.125 に対する max|ΔRGB| > 8 / > 32 の画素数)に、Zen の差(Zen の T 0.125 に対する)が
等しくなる Zen の主ビューの三角形を、T の掃引から三角形数の対数で補間する(diff8 と diff32 のそれぞれ。両方を満たす = 大きい方)。
除く画素: 両エンジンとも自分の葉の資産の画素(Zen = RasterClass のマスク、UE = Masked の部品を隠した参照との差)。UE は同じ設定を 2 回撮って
違った画素(床)も除く。
分解: 合計の比 = 遮蔽なしの描画量の比(LOD 側)× 遮蔽で残る割合の比(遮蔽側)。三角形 ÷ クラスタの比も出す。葉の資産を除いた三角形でも同じ表。

例:
    uv run --system-certs --script Engine/Tools/MeshletBench/ue_gap_report.py --zen <BENCH_OUT>/gap/a64 --ue <UE の撮影の置き場>
"""
import argparse
import json
import math
import sys
from pathlib import Path

import numpy as np
from PIL import Image

import bench_common  # noqa: F401  (stdout を UTF-8 に)


def load(path):
    return np.asarray(Image.open(path).convert("RGB")).astype(np.int16)


def interp(xs, ys, target):
    """xs(差)が target に達する ys(三角形)を、ys の対数で線形補間(xs は k の昇順で増える)。"""
    for i in range(len(xs) - 1):
        a, b = xs[i], xs[i + 1]
        if (a <= target <= b) or (b <= target <= a):
            if a == b:
                return ys[i]
            s = (target - a) / (b - a)
            return math.exp(math.log(ys[i]) + s * (math.log(ys[i + 1]) - math.log(ys[i])))
    return float("nan")


def interp_linear(xs, ys, target):
    for i in range(len(xs) - 1):
        a, b = xs[i], xs[i + 1]
        if (a <= target <= b) or (b <= target <= a):
            s = 0.0 if a == b else (target - a) / (b - a)
            return ys[i] + s * (ys[i + 1] - ys[i])
    return float("nan")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--zen", required=True)
    parser.add_argument("--ue", required=True)
    parser.add_argument("--dilate", type=int, default=1)
    args = parser.parse_args()
    ue = Path(args.ue)
    stats = json.load(open(ue / "stats.json", encoding="utf-8"))
    table = []
    for cam_dir in sorted(Path(args.zen).iterdir()):
        rows_path = cam_dir / "rows.json"
        if not rows_path.exists():
            continue
        z = json.load(open(rows_path, encoding="utf-8"))
        cam = z["camera"]["name"]
        try:
            refa, refb = load(ue / f"{cam}_refa_WorldNormal.png"), load(ue / f"{cam}_refb_WorldNormal.png")
            m1, nlref = load(ue / f"{cam}_m1_WorldNormal.png"), load(ue / f"{cam}_nlref_WorldNormal.png")
        except FileNotFoundError as e:
            print(f"{cam}: UE の画像が無い ({e})")
            continue
        floor = np.abs(refa - refb).max(axis=2) > 0
        leaf = np.abs(refa - nlref).max(axis=2) > 0
        for _ in range(args.dilate):
            g = leaf.copy()
            g[1:, :] |= leaf[:-1, :]; g[:-1, :] |= leaf[1:, :]; g[:, 1:] |= leaf[:, :-1]; g[:, :-1] |= leaf[:, 1:]
            leaf = g
        d = np.abs(m1 - refa).max(axis=2)
        keep_all = ~floor
        keep_nl = ~floor & ~leaf
        ue_q = {"diff8": int((d[keep_all] > 8).sum()), "diff32": int((d[keep_all] > 32).sum()),
                "diff8NoLeaf": int((d[keep_nl] > 8).sum()), "diff32NoLeaf": int((d[keep_nl] > 32).sum())}
        s = lambda tag: stats.get(f"{cam}_{tag}", {})
        num = lambda v: int(v) if isinstance(v, str) and v.isdigit() else float("nan")
        u = {"tris": num(s("m1").get("tris")), "clusters": num(s("m1").get("clusters")), "trisOcc0": num(s("m1h0").get("tris")),
             "clustersOcc0": num(s("m1h0").get("clusters")), "trisNoLeaf": num(s("nlm1").get("tris")),
             "trisNoLeafOcc0": num(s("nlm1h0").get("tris")), "clustersNoLeaf": num(s("nlm1").get("clusters"))}
        rows = z["rows"]
        ks = [r["k"] for r in rows]
        out = {"camera": cam, "uePixels": {"floor": int(floor.sum()), "leaf": int(leaf.sum())}, "zenLeafPixels": z["leafPixels"], "ueQuality": ue_q, "ue": u}
        for label, zkey, uk8, uk32 in (("全画素", "nrm", "diff8", "diff32"), ("葉を除く", "nrmNoLeaf", "diff8NoLeaf", "diff32NoLeaf")):
            d8 = [r[zkey]["diff8"] for r in rows]
            d32 = [r[zkey]["diff32"] for r in rows]
            k8 = interp_linear(d8, ks, ue_q[uk8])
            k32 = interp_linear(d32, ks, ue_q[uk32])
            # 両方を満たす = 小さい k(細かい側)
            k_eq = min(k8, k32) if not (math.isnan(k8) or math.isnan(k32)) else (k8 if math.isnan(k32) else k32)
            at = lambda key: interp([r["k"] for r in rows], [max(r[key], 1) for r in rows], k_eq) if not math.isnan(k_eq) else float("nan")
            zt, zm, zc = at("triangles"), at("masked"), at("clusters")
            zo, zom, zoc = at("occ0Triangles"), at("occ0Masked"), at("occ0Clusters")
            out[label] = {"k8": k8, "k32": k32, "k": k_eq, "zen": {"tris": zt, "masked": zm, "clusters": zc, "trisOcc0": zo, "maskedOcc0": zom, "clustersOcc0": zoc}}
        table.append(out)

    def ratio(a, b):
        return a / b if b and not (math.isnan(a) or math.isnan(b)) else float("nan")

    def gm(values):
        v = [x for x in values if not math.isnan(x) and x > 0]
        return math.exp(sum(math.log(x) for x in v) / len(v)) if v else float("nan")

    print("カメラ | 画質の範囲 | Zen の k(diff8 / diff32 → 採用)| 主ビューの三角形の比 | 遮蔽なしの比(LOD 側)| 遮蔽で残る割合の比(遮蔽側)| 三角形 ÷ クラスタの比")
    summary = {"全画素": [], "葉を除く": []}
    for t in table:
        u = t["ue"]
        for label in ("全画素", "葉を除く"):
            e = t[label]
            zen = e["zen"]
            if label == "全画素":
                zt, zo, zc, ut, uo, uc = zen["tris"], zen["trisOcc0"], zen["clusters"], u["tris"], u["trisOcc0"], u["clusters"]
            else:  # 葉の資産を除いた三角形(Zen = 主ビュー − Masked、UE = 葉を隠した NaniteStats)
                zt, zo, zc = zen["tris"] - zen["masked"], zen["trisOcc0"] - zen["maskedOcc0"], zen["clusters"]
                ut, uo, uc = u["trisNoLeaf"], u["trisNoLeafOcc0"], u["clustersNoLeaf"]
            total = ratio(zt, ut)
            lod = ratio(zo, uo)
            occ = ratio(ratio(zt, zo), ratio(ut, uo))
            tpc = ratio(ratio(zen["tris"], zen["clusters"]), ratio(u["tris"], u["clusters"]))
            summary[label].append((total, lod, occ, tpc))
            print(f"{t['camera']} | {label} | {e['k8']:.2f} / {e['k32']:.2f} → {e['k']:.2f} | {total:.2f} | {lod:.2f} | {occ:.2f} | {tpc:.2f}")
    for label, vals in summary.items():
        if vals:
            print(f"幾何平均 | {label} | | {gm([v[0] for v in vals]):.2f} | {gm([v[1] for v in vals]):.2f} | {gm([v[2] for v in vals]):.2f} | {gm([v[3] for v in vals]):.2f}")
    (Path(args.zen) / "ue_gap.json").write_text(json.dumps(table, ensure_ascii=False, indent=1), encoding="utf-8")
    print(f"詳細: {Path(args.zen) / 'ue_gap.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
