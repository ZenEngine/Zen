#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""クラスタごとの誤差の見積もりと実際(MeshletProxyMetric.DISABLED_ClusterErrorAudit の MeshletClusterAudit.json)を部品の種類ごとにまとめる
(Docs/Design/MeshletCookQuality.md §62)。

実際 = max(輪郭のずれ, 面のずれ)(既定 = 面のずれの中央値。--p90 = 面のずれの 90 パーセンタイル)。分類: 予測 ≫ 実際(実際 < 予測 ÷ 4)/
予測 ≪ 実際(実際 > 2 × 予測 かつ > 0.5 px)/ 合う。重み = クラスタの三角形。法線の差 = そのクラスタが描いた画素のうち法線ビューの差 > 8 の割合。

例:
    uv run --script Engine/Tools/MeshletBench/cluster_audit_report.py Samples/Sandbox/Saved/MeshletClusterAudit.json
"""
import argparse
import json
import sys
from collections import defaultdict

import bench_common  # noqa: F401  (stdout を UTF-8 に)

KINDS = ["細い(柱・手すり)", "縁(帯・角)", "平面", "曲面・その他", "LOD0"]


def weighted_median(pairs):
    pairs = sorted(pairs)
    total = sum(w for _, w in pairs)
    acc = 0.0
    for x, w in pairs:
        acc += w
        if acc >= total / 2:
            return x
    return float("nan")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("result")
    parser.add_argument("--p90", action="store_true", help="面のずれを 90 パーセンタイルで取る(最大寄り)")
    args = parser.parse_args()
    d = json.load(open(args.result, encoding="utf-8"))
    rows = [r for r in d["clusters"]]
    surface_key = "surfaceP90" if args.p90 else "surface"
    by_kind = defaultdict(list)
    for r in rows:
        by_kind[r["kind"]].append(r)
    total = sum(r["triangles"] for r in rows)
    print(f"T {d['threshold']}・変種 '{d['variant'] or '既定'}'・クラスタ×視点 {len(rows)}・面のずれ = {'90 パーセンタイル' if args.p90 else '中央値'}")
    print("種類 | 三角形の割合 | 予測 ≫ 実際 | 合う | 予測 ≪ 実際 | 予測の中央値 px | 実際の中央値 px | 予測 ÷ 実際の中央値 | 法線の差 > 8 の画素(≫ の群 / 合う・≪ の群)")
    for k in sorted(by_kind):
        rs = by_kind[k]
        w = sum(r["triangles"] for r in rs)
        if k == 4:
            print(f"{KINDS[k]} | {100 * w / total:.1f}% | − | − | − | 0 | − | − | −")
            continue
        buckets = [0.0, 0.0, 0.0]
        nd = [[0.0, 0.0], [0.0, 0.0]]  # [≫ / その他][> 8 の画素, 画素]
        for r in rs:
            actual = max(r["silhouette"], r[surface_key])
            p = r["predicted"]
            b = 0 if actual < p / 4 else (2 if actual > 2 * p and actual > 0.5 else 1)
            buckets[b] += r["triangles"]
            g = 0 if b == 0 else 1
            nd[g][0] += r.get("normalDiff8Share", 0.0) * r["pixels"]
            nd[g][1] += r["pixels"]
        pred = weighted_median([(r["predicted"], r["triangles"]) for r in rs])
        act = weighted_median([(max(r["silhouette"], r[surface_key]), r["triangles"]) for r in rs])
        ratio = weighted_median([(r["predicted"] / max(max(r["silhouette"], r[surface_key]), 1e-3), r["triangles"]) for r in rs])
        nds = " / ".join(f"{100 * a / b:.1f}%" if b > 0 else "−" for a, b in nd)
        print(f"{KINDS[k]} | {100 * w / total:.1f}% | {100 * buckets[0] / w:.1f}% | {100 * buckets[1] / w:.1f}% | {100 * buckets[2] / w:.1f}% | "
              f"{pred:.2f} | {act:.3f} | {ratio:.1f} | {nds}")
    print("\n資産ごと(三角形の重み): 資産 | 予測 ≫ 実際 | 予測 ≪ 実際 | 多い種類")
    by_asset = defaultdict(list)
    for r in rows:
        by_asset[r["asset"]].append(r)
    for name, rs in by_asset.items():
        rs = [r for r in rs if r["kind"] != 4]
        w = sum(r["triangles"] for r in rs) or 1
        over = under = 0.0
        kinds = defaultdict(float)
        for r in rs:
            actual = max(r["silhouette"], r[surface_key])
            p = r["predicted"]
            over += r["triangles"] if actual < p / 4 else 0
            under += r["triangles"] if actual > 2 * p and actual > 0.5 else 0
            kinds[r["kind"]] += r["triangles"]
        top = max(kinds, key=kinds.get) if kinds else 4
        print(f"{name} | {100 * over / w:.0f}% | {100 * under / w:.0f}% | {KINDS[top]} {100 * kinds[top] / w:.0f}%")
    return 0


if __name__ == "__main__":
    sys.exit(main())
