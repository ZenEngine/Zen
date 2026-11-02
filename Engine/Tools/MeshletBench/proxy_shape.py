#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""代理の物差しの結果から、変種ごとの形の内訳を出す(Docs/Design/MeshletCookQuality.md §58 の頂点の内訳)。

資産を合わせて段ごとに: クラスタ数・三角形・三角形 / クラスタ・頂点の参照 / クラスタ・一意の頂点 / 三角形・属性の切れ目による割れ
(一意の頂点 − 一意の位置)・cook が足した頂点。全体: メッシュの頂点数(元 + 足した)。Masked の資産(bench_common.is_masked_asset)は別。

例:
    uv run --script Engine/Tools/MeshletBench/proxy_shape.py base,full <out>/b1/result.json <out>/b2/result.json
"""
import sys

from bench_common import is_masked_asset, load_proxy_results


def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    labels = sys.argv[1].split(",")
    _, assets = load_proxy_results(sys.argv[2:], labels)
    groups = {"Masked 以外": [a for a in assets if not is_masked_asset(*a)], "Masked": [a for a in assets if is_masked_asset(*a)]}
    keys = ("clusters", "triangles", "vertexRefs", "uniqueVertices", "uniquePositions", "appendedVertices")
    for gname, chosen in groups.items():
        if not chosen:
            continue
        print(f"\n== {gname}({len(chosen)} 資産)")
        for label in labels:
            vertices = sum(d[label]["vertices"] for _, d in chosen)
            source = sum(d[label].get("sourceVertices", 0) for _, d in chosen)
            levels = max(len(d[label].get("levels", [])) for _, d in chosen)
            print(f"[{label}] メッシュの頂点 {vertices:,}(元 {source:,}・足した {vertices - source:,} = 元の {100 * (vertices - source) / max(source, 1):.0f}%)"
                  f"・クラスタ {sum(d[label]['clusters'] for _, d in chosen):,}")
            print("  段 | クラスタ | 三角形 | 三角形/クラスタ | 頂点の参照/クラスタ | 一意の頂点/三角形 | 割れ(一意の頂点−位置)/位置 | 足した頂点/一意の頂点")
            for level in range(levels):
                s = {k: 0 for k in keys}
                for _, d in chosen:
                    ls = d[label].get("levels", [])
                    if level < len(ls):
                        for k in keys:
                            s[k] += ls[level][k]
                if s["clusters"] == 0:
                    continue
                split = s["uniqueVertices"] - s["uniquePositions"]
                print(f"  {level} | {s['clusters']:,} | {s['triangles']:,} | {s['triangles'] / s['clusters']:.1f} | {s['vertexRefs'] / s['clusters']:.1f} | "
                      f"{s['uniqueVertices'] / max(s['triangles'], 1):.3f} | {split / max(s['uniquePositions'], 1):.3f} | "
                      f"{s['appendedVertices'] / max(s['uniqueVertices'], 1):.3f}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
