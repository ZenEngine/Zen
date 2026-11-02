#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""§65 の集計: MeshletProxyMetric.DISABLED_WholeLodCompare の MeshletWholeLod.json を c01 の三角形の重みで合計する。

資産の重み w = c01 で描いた三角形(c01placement.json)÷ (a) の三角形 = (a) の合計が c01 の描画量の混ざり方になる。
(a) ÷ (b) = DAG の作り方の損、(b) ÷ (c) = 簡約器の損(meshoptimizer 対 UE)、(bH) ÷ (c) = 簡約器を Hoppe にしたときの簡約器の損。
割合 = 対数の比(log(a/b) ÷ log(a/c))。部品の種類は LOD0 のクラスタの形で三角形の多いもの。

例:
    uv run --script Engine/Tools/MeshletBench/whole_lod_report.py Samples/Sandbox/Saved/MeshletWholeLod.json
"""
import argparse
import json
import math
import sys
from collections import defaultdict

from bench_common import SAMPLES_DIR

KINDS = ["細い(柱・手すり)", "縁(帯・角)", "平面", "曲面・その他", "LOD0"]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("result")
    parser.add_argument("--placement", default=str(SAMPLES_DIR / "c01placement.json"))
    args = parser.parse_args()
    d = json.load(open(args.result, encoding="utf-8"))
    weight_of = {a["guid"]: a["drawnTris"] for a in json.load(open(args.placement, encoding="utf-8"))}
    groups = defaultdict(lambda: [0.0, 0.0, 0.0, 0.0, 0])
    skipped = []
    print("資産 | 種類 | c01 の三角形 | (a) DAG | (b) meshopt | (bH) Hoppe | (c) UE | a/b | b/c | bH/c")
    for a in d["assets"]:
        if a["a"] <= 0 or a["c"] <= 0 or a["externalLevels"] == 0:
            skipped.append(a["name"])
            continue
        kind = max(range(4), key=lambda k: a["kinds"][k])
        w = weight_of.get(a["guid"], 0) / a["a"]
        for key in ("all", kind):
            g = groups[key]
            g[0] += w * a["a"]; g[1] += w * a["b"]; g[2] += w * a["bH"]; g[3] += w * a["c"]; g[4] += 1
        print(f"{a['name']} | {KINDS[kind]} | {weight_of.get(a['guid'], 0):,} | {a['a']:.0f} | {a['b']:.0f} | {a['bH']:.0f} | {a['c']:.0f} | "
              f"{a['a'] / a['b']:.2f} | {a['b'] / a['c']:.2f} | {a['bH'] / a['c']:.2f}")
    if skipped:
        print(f"外した資産(UE の段が無い・三角形 0): {', '.join(skipped)}")
    print("\n群 | 資産 | (a)/(c) 合計 | (a)/(b) DAG の損 | (b)/(c) 簡約器の損 | DAG の割合 | (bH)/(c) Hoppe の簡約器の損 | (a)/(bH)")
    for key in ["all"] + list(range(4)):
        if key not in groups:
            continue
        A, B, H, C, n = groups[key]
        total, dag, simp = A / C, A / B, B / C
        share = math.log(dag) / math.log(total) if total != 1 else float("nan")
        name = "全体(c01 の重み)" if key == "all" else KINDS[key]
        print(f"{name} | {n} | {total:.2f} | {dag:.2f} | {simp:.2f} | {100 * share:.0f}% | {H / C:.2f} | {A / H:.2f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
