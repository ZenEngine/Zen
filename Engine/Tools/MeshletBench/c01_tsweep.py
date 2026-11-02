#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy", "pillow"]
# ///
"""c01 で変種ごとに LOD のしきい値を倍率 k で振り(主ビュー T = 0.8k・影 T = 1.0k)、基準の k = 1 と同じ画質に要る三角形を補間する
(Docs/Design/MeshletMultiMaterialClusters.md §9.1 と同じ手順)。

参照 = 基準の cook の主ビュー T 0.125(影は既定)。画質 = 最終色 / 法線ビューの、参照に対する画素ごとの差の平均(水面の行 ≥ 560 を除く)。
三角形 = 主ビュー(Masked の内訳つき)と影のカスケードの合計。同じ画質への補間は三角形数の対数で線形。Masked の三角形は別の欄。

例:
    uv run --script Engine/Tools/MeshletBench/c01_tsweep.py --name s1 --ks 0.7,1,1.4 base=<置き場>/Cooked full=<置き場>/Cooked
    (先頭が基準)
"""
import argparse
import json
import math
import sys
from pathlib import Path

from bench_common import BENCH_OUT, at_quality
from c01_lib import image_error, leaf_mask, run


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True)
    parser.add_argument("--ks", default="0.7,1,1.4")
    parser.add_argument("--exclude-leaf", action="store_true",
                        help="葉の資産(Masked の材質)の画素を除いた画質の欄を足す(§62。マスクは基準の置き場で 1 回撮る)")
    parser.add_argument("variants", nargs="+", help="<ラベル>=<Cooked のフォルダ>(先頭が基準)")
    args = parser.parse_args()
    out = BENCH_OUT / "tsweep" / args.name
    pairs = [v.split("=", 1) for v in args.variants]
    ks = [float(k) for k in args.ks.split(",")]
    if 1.0 not in ks:
        ks.append(1.0)
    ks.sort()
    base_label, base_cooked = pairs[0]
    ref_path = out / "ref.json"
    if ref_path.exists():
        ref = json.loads(ref_path.read_text(encoding="utf-8"))
    else:
        ref = run(out, "ref", Path(base_cooked), "r.VisBuffer.LodPixelError 0.125")
        ref_path.write_text(json.dumps(ref, ensure_ascii=False), encoding="utf-8")
    mask = leaf_mask(out, Path(base_cooked)) if args.exclude_leaf else None
    if mask is not None:
        print(f"葉の資産の画素: {int(mask[:560].sum()):,}(水面より上の {100 * mask[:560].mean():.1f}%)", flush=True)
    rows = {}
    for label, cooked in pairs:
        rows[label] = []
        for k in ks:
            cache = out / f"{label}_k{k}.json"
            if cache.exists():
                r = json.loads(cache.read_text(encoding="utf-8"))
            else:
                r = run(out, f"{label}_k{k}", Path(cooked), f"r.VisBuffer.LodPixelError {0.8 * k:.4f};r.Shadow.Meshlet.LodPixelError {k:.4f}")
                cache.write_text(json.dumps(r, ensure_ascii=False), encoding="utf-8")
            st = r["stats"]
            main_stats = st["main.phase1"]
            shadow = sum(st[c]["triangles"] for c in st if c.startswith("cascade"))
            lit = image_error(r["shots"]["lit"], ref["shots"]["lit"])
            nrm = image_error(r["shots"]["nrm"], ref["shots"]["nrm"])
            extra = {}
            if mask is not None:
                extra = {"litNoLeaf": image_error(r["shots"]["lit"], ref["shots"]["lit"], exclude=mask)["mean"],
                         "nrmNoLeaf": image_error(r["shots"]["nrm"], ref["shots"]["nrm"], exclude=mask)["mean"]}
            rows[label].append({"k": k, "lit": lit["mean"], "nrm": nrm["mean"], **extra, "main": main_stats["triangles"],
                                "masked": main_stats["maskedTriangles"], "opaque": main_stats["triangles"] - main_stats["maskedTriangles"],
                                "shadow": shadow, "clusters": main_stats["clusters"], "capacity": r["capacity"]})
            print(label, k, json.dumps(rows[label][-1], ensure_ascii=False), flush=True)
    (out / "rows.json").write_text(json.dumps(rows, ensure_ascii=False, indent=1), encoding="utf-8")
    base_at1 = next(x for x in rows[base_label] if x["k"] == 1.0)
    print(f"\n同じ画質(基準 {base_label} の k = 1)に要る三角形 ÷ 基準(対数線形の補間)")
    print("変種 | 画質 | k | 主ビュー | 主ビューの不透明 | 主ビューの Masked | 影")
    for label, rs in rows.items():
        for metric in ("lit", "nrm") + (("litNoLeaf", "nrmNoLeaf") if mask is not None else ()):
            q = [x[metric] for x in rs]
            k_at = at_quality(q, [x["k"] for x in rs], base_at1[metric])
            cells = []
            for key in ("main", "opaque", "masked", "shadow"):
                v = at_quality(q, [max(x[key], 1) for x in rs], base_at1[metric])
                cells.append(f"{(v / max(base_at1[key], 1) - 1) * 100:+.1f}%" if not math.isnan(v) else "nan")
            print(f"{label} | {metric} | {k_at:.2f} | " + " | ".join(cells))
    return 0


if __name__ == "__main__":
    sys.exit(main())
