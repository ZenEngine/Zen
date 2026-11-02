#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""代理の物差しの結果の集計(Docs/Design/MeshletCookQuality.md §54〜§59)。

変種ごとに基準との比を出す: 共通の T(全資産の合計を同じ T で切る = 実行時と同じ。資産のブートストラップ 2000 回の 5〜95%)、
資産ごとの T(資産ごとに基準の T 0.8 と同じ画質へ補間した三角形の合計と中央値)、その差、頂点数。
資産は Masked(代理が記録した Masked の割合 ≥ 0.5。古い結果は名前で推測)とそれ以外に分けて出し、加えて
「全体(重み付き)」= Masked の資産の画質と三角形に重みを掛け、基準の T 0.8 の三角形に占める Masked の割合を --masked-share(c01 の主ビューの
Masked の三角形の割合。既定 0.20)に合わせて合計した共通の T を出す。--weight c01(§60)= 代わりに資産ごとに c01 の主ビューで描いた
三角形(c01_placement.py の place 行の重みの和)÷ 代理の基準の T 0.8 の三角形 を重みにする(代理の全体の資産の混ざり方を c01 にそろえる)。
指標 = 平均誤差(sumAbs)と diff32。

例:
    uv run --script Engine/Tools/MeshletBench/proxy_report.py --base base full,noGC <out>/b1/result.json <out>/b2/result.json
"""
import argparse
import math
import random
import sys

from bench_common import at_quality, is_masked_asset, load_proxy_results


def curves(d, label, metric, weight=1.0):
    v = d[label]
    return [weight * sum(x) for x in v[metric]], [weight * sum(x) for x in v["triangles"]]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--base", required=True, help="基準のラベル")
    parser.add_argument("variants", help="比べる変種のラベル(カンマ区切り)")
    parser.add_argument("results", nargs="+", help="result.json")
    parser.add_argument("--bootstrap", type=int, default=2000)
    parser.add_argument("--masked-share", type=float, default=0.20, help="全体の重み付けで合わせる Masked の三角形の割合(c01 の主ビュー)")
    parser.add_argument("--exclude-masked", action="store_true",
                        help="葉の資産(Masked のマテリアルを 1 つでも持つ = maskedShare > 0)を集計から外す(§62。c01 の葉を除いた欄と合わせる)")
    parser.add_argument("--weight", choices=("masked", "c01"), default="masked",
                        help="全体の重み: masked = Masked の割合を --masked-share に合わせる / c01 = 資産ごとに c01 で描いた三角形に合わせる")
    parser.add_argument("--compose", action="append", default=[],
                        help="<新ラベル>=<変種>/<Masked を含む資産の変種>: Masked のマテリアルを 1 つでも持つ資産(maskedShare > 0。c01_compose.py の一覧と"
                             "同じ選び方)だけ別の変種の結果を使う合成(§59 の手順 2)。新ラベルを variants に書く")
    args = parser.parse_args()
    labels = args.variants.split(",")
    composed = {}
    for c in args.compose:
        new, rest = c.split("=", 1)
        composed[new] = rest.split("/", 1)
    needed = [args.base] + [l for l in labels if l not in composed] + [x for pair in composed.values() for x in pair]
    thresholds, assets = load_proxy_results(args.results, list(dict.fromkeys(needed)))
    for _, d in assets:
        for new, (variant, masked_variant) in composed.items():
            d[new] = d[masked_variant] if (d["__asset"].get("maskedShare") or 0) > 0 else d[variant]
    if args.exclude_masked:
        before = len(assets)
        assets = [(n, d) for n, d in assets if not (d["__asset"].get("maskedShare") or 0) > 0]
        print(f"葉の資産を除いた: {before - len(assets)} 資産")
    if not assets:
        print("資産が無い(ラベルを確かめる)", file=sys.stderr)
        return 2
    bi = thresholds.index(0.8)
    nt = len(thresholds)
    masked_flag = {id(d): is_masked_asset(name, d) for name, d in assets}

    def common_t(chosen, label, metric, weights=None):
        bq = [0.0] * nt; bn = [0.0] * nt; q = [0.0] * nt; n = [0.0] * nt
        for _, d in chosen:
            w = weights.get(id(d), 0.0) if weights else 1.0
            cq, cn = curves(d, args.base, metric, w)
            vq, vn = curves(d, label, metric, w)
            for t in range(nt):
                bq[t] += cq[t]; bn[t] += cn[t]; q[t] += vq[t]; n[t] += vn[t]
        return at_quality(q, n, bq[bi]) / bn[bi]

    def split_at_common_t(label, metric, weights):
        """c01 の表と同じ列: 全体(重み付き)で基準の T 0.8 と同じ画質になる T(閾値の添字で対数線形に補間)での、主ビュー・不透明・Masked の
        三角形 ÷ 基準の T 0.8 の値。c01 の「Masked」の欄は全体で画質をそろえた k での Masked の三角形なので、Masked の群だけで画質をそろえた
        値(下の Masked の表)とは別の量。"""
        def sums(lbl, flag=None):
            q = [0.0] * nt; n = [0.0] * nt
            for _, d in assets:
                if flag is not None and masked_flag[id(d)] != flag:
                    continue
                w = weights.get(id(d), 0.0)
                cq, cn = curves(d, lbl, metric, w)
                for t in range(nt):
                    q[t] += cq[t]; n[t] += cn[t]
            return q, n
        bq, _ = sums(args.base)
        vq, _ = sums(label)
        target = bq[bi]
        pos = float("nan")
        for t in range(nt - 1):
            a, b = vq[t], vq[t + 1]
            if (a <= target <= b) or (b <= target <= a):
                pos = t + (0.0 if a == b else (target - a) / (b - a))
                break
        if math.isnan(pos):
            return [float("nan")] * 3

        def at(n):
            i = min(int(pos), nt - 2)
            f = pos - i
            if n[i] <= 0 or n[i + 1] <= 0:
                return n[i]
            return math.exp(math.log(n[i]) + f * (math.log(n[i + 1]) - math.log(n[i])))
        out = []
        for flag in (None, False, True):
            _, bn = sums(args.base, flag)
            _, vn = sums(label, flag)
            out.append(at(vn) / bn[bi] if bn[bi] > 0 else float("nan"))
        return out

    def per_asset_t(chosen, label, metric):
        total_v = total_b = 0.0
        ratios = []
        for _, d in chosen:
            cq, cn = curves(d, args.base, metric)
            if cq[bi] <= 0 or cn[bi] <= 0:
                continue
            vq, vn = curves(d, label, metric)
            m = at_quality(vq, vn, cq[bi])
            if math.isnan(m):
                continue
            total_v += m; total_b += cn[bi]; ratios.append(m / cn[bi])
        ratios.sort()
        return (total_v / total_b if total_b else float("nan")), (ratios[len(ratios) // 2] if ratios else float("nan")), len(ratios)

    def pct(x):
        return f"{(x - 1) * 100:+.1f}%" if not math.isnan(x) else "nan"

    def bootstrap(chosen, label, weights=None):
        rng = random.Random(1)
        boots = sorted(r for r in (common_t([chosen[rng.randrange(len(chosen))] for _ in chosen], label, "sumAbs", weights)
                                   for _ in range(args.bootstrap)) if not math.isnan(r))
        return f"({pct(boots[int(0.05 * len(boots))])}..{pct(boots[int(0.95 * len(boots)) - 1])})" if boots else ""

    masked = [a for a in assets if masked_flag[id(a[1])]]
    opaque = [a for a in assets if not masked_flag[id(a[1])]]
    base_tris = {flag: sum(sum(d[args.base]["triangles"][bi]) for _, d in assets if masked_flag[id(d)] == flag) for flag in (True, False)}
    share = base_tris[True] / max(base_tris[True] + base_tris[False], 1)
    weights = None
    note = ")"
    if args.weight == "c01":
        weights = {}
        for _, d in assets:
            base_n = sum(d[args.base]["triangles"][bi])
            c01 = d["__asset"].get("c01Weight") or 0.0
            weights[id(d)] = c01 / base_n if base_n > 0 else 0.0
        missing = sum(1 for _, d in assets if not d["__asset"].get("c01Weight"))
        weighted_masked = sum(weights[id(d)] * sum(d[args.base]["triangles"][bi]) for _, d in masked)
        weighted_all = sum(weights[id(d)] * sum(d[args.base]["triangles"][bi]) for _, d in assets)
        note = (f" → 資産ごとに c01 で描いた三角形に合わせる。Masked の割合 {100 * weighted_masked / max(weighted_all, 1):.1f}%"
                + (f"・c01 の重みが無い資産 {missing}(重み 0)" if missing else "") + ")")
    elif masked and opaque and 0 < args.masked_share < 1:
        # Masked の重み w: w × M / (w × M + O) = s → w = s × O / ((1 − s) × M)
        wm = args.masked_share * base_tris[False] / ((1 - args.masked_share) * base_tris[True])
        weights = {id(d): (wm if masked_flag[id(d)] else 1.0) for _, d in assets}
        note = f" → 重み {wm:.2f} で {args.masked_share * 100:.0f}% に合わせる)"
    print(f"基準 = {args.base}。資産: Masked 以外 {len(opaque)}・Masked {len(masked)}(標本の Masked の三角形の割合 {share * 100:.1f}%" + note)
    if weights:
        print("\n== 全体(重み付き)")
        print("変種 | 共通の T 平均誤差(90%) | 共通の T diff32 | 頂点")
        for label in labels:
            c = common_t(assets, label, "sumAbs", weights)
            c32 = common_t(assets, label, "diff32", weights)
            verts = sum(d[label]["vertices"] for _, d in assets) / sum(d[args.base]["vertices"] for _, d in assets)
            print(f"{label} | {pct(c)} {bootstrap(assets, label, weights) if args.bootstrap > 0 else ''} | {pct(c32)} | {pct(verts)}")
        print("\n== 全体(重み付き)で画質をそろえた T での内訳(c01 の表と同じ列。平均誤差 / diff32)")
        print("変種 | 主ビュー | 不透明 | Masked")
        for label in labels:
            cells = []
            for metric in ("sumAbs", "diff32"):
                cells.append(split_at_common_t(label, metric, weights))
            print(f"{label} | " + " | ".join(f"{pct(cells[0][i])} / {pct(cells[1][i])}" for i in range(3)))
    for gname, chosen in (("Masked 以外", opaque), ("Masked", masked)):
        if not chosen:
            continue
        print(f"\n== {gname}")
        print("変種 | 共通の T 平均誤差(90%) | 資産ごとの T(中央値・数) | 差(共通 − 資産ごと) | 共通の T diff32 | 資産ごと diff32 | 頂点")
        for label in labels:
            c = common_t(chosen, label, "sumAbs")
            ci = bootstrap(chosen, label) if args.bootstrap > 0 and len(chosen) >= 10 else ""
            p, med, cnt = per_asset_t(chosen, label, "sumAbs")
            c32 = common_t(chosen, label, "diff32")
            p32, _, _ = per_asset_t(chosen, label, "diff32")
            gap = (c - p) * 100 if not (math.isnan(c) or math.isnan(p)) else float("nan")
            verts = sum(d[label]["vertices"] for _, d in chosen) / sum(d[args.base]["vertices"] for _, d in chosen)
            print(f"{label} | {pct(c)} {ci} | {pct(p)}(中央値 {pct(med)}・{cnt}) | {gap:+.1f} pt | {pct(c32)} | {pct(p32)} | {pct(verts)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
