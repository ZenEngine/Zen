#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""c01 の配置の分布を取り出し、代理の物差しの標本を作る(Docs/Design/MeshletCookQuality.md §60)。

1. c01 を 1 run(stats.Meshlet.DumpVisible = 主ビューの可視クラスタ・インスタンス・メッシュレコードの書き出し)。
2. Zen-RendererTests の MeshletErrorAttribution.DISABLED_VisibleDumpByAsset で、書き出しを cook 済みの資産とインスタンスへ対応づける
   (MeshletVisibleByInstance.csv = インスタンスごとの描いた三角形とモデル行列)。
3. インスタンスごとに c01 のカメラの位置を資産の空間へ戻し(モデル行列の逆)、資産ごとの `place` 行にする。
   重み = そのインスタンスが c01 で描いた三角形。資産は描いた三角形の多い順に並べ、上位 --top 個を標本にする。

出力(既定 Engine/Tools/MeshletBench/samples/):
    c01top<N>.txt   = 代理の依頼の資産の一覧(asset 行 + place 行)。proxy.py --assets に渡す
    c01placement.json = 資産ごとの c01 の描いた三角形・インスタンス数・距離(ワールド)・拡大・画面上の半径の分布

例:
    uv run --script Engine/Tools/MeshletBench/c01_placement.py --cooked Samples/Sandbox/Saved/MeshletBench/c01/a58_base/Cooked --top 120
"""
import argparse
import csv
import json
import math
import re
import subprocess
import sys
from pathlib import Path

from bench_common import BENCH_OUT, SAMPLES_DIR, SAVED, binaries
from c01_lib import CAMERA, run

FOV_Y_DEGREES = 58.7155
SCREEN_HEIGHT = 1080


def inverse_affine(m):
    """列メジャー 4x4(m[4k..4k+3] = 列 k)のアフィン変換の逆を (3x3 の逆, 平行移動) で返す。"""
    a = [[m[0], m[4], m[8]], [m[1], m[5], m[9]], [m[2], m[6], m[10]]]
    t = [m[12], m[13], m[14]]
    det = (a[0][0] * (a[1][1] * a[2][2] - a[1][2] * a[2][1]) - a[0][1] * (a[1][0] * a[2][2] - a[1][2] * a[2][0])
           + a[0][2] * (a[1][0] * a[2][1] - a[1][1] * a[2][0]))
    if abs(det) < 1e-20:
        return None
    inv = [[(a[1][1] * a[2][2] - a[1][2] * a[2][1]) / det, (a[0][2] * a[2][1] - a[0][1] * a[2][2]) / det, (a[0][1] * a[1][2] - a[0][2] * a[1][1]) / det],
           [(a[1][2] * a[2][0] - a[1][0] * a[2][2]) / det, (a[0][0] * a[2][2] - a[0][2] * a[2][0]) / det, (a[0][2] * a[1][0] - a[0][0] * a[1][2]) / det],
           [(a[1][0] * a[2][1] - a[1][1] * a[2][0]) / det, (a[0][1] * a[2][0] - a[0][0] * a[2][1]) / det, (a[0][0] * a[1][1] - a[0][1] * a[1][0]) / det]]
    return inv, t


def to_local(m, world):
    r = inverse_affine(m)
    if r is None:
        return None
    inv, t = r
    d = [world[i] - t[i] for i in range(3)]
    return [sum(inv[i][j] * d[j] for j in range(3)) for i in range(3)]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cooked", required=True, help="c01 を撮る置き場の Cooked(c01_cook.py の出力)")
    parser.add_argument("--top", type=int, default=120, help="標本にする資産の数(c01 で描いた三角形の多い順)")
    parser.add_argument("--out", default=str(SAMPLES_DIR), help="標本の出力先")
    parser.add_argument("--config", default="Profile")
    parser.add_argument("--reuse", action="store_true", help="既にある MeshletVisibleByInstance.csv をそのまま使う(1・2 を飛ばす)")
    parser.add_argument("--subset", default=None,
                        help="この標本(asset 行)にある資産だけを、c01 で見えたものすべて標本にする(--top の代わり)。出力 = <標本の名前>_placed.txt")
    args = parser.parse_args()
    cooked = Path(args.cooked).resolve()
    if not cooked.is_dir():
        print(f"cooked が無い: {cooked}", file=sys.stderr)
        return 2
    instance_csv = SAVED / "MeshletVisibleByInstance.csv"
    asset_csv = SAVED / "MeshletVisibleByAsset.csv"
    if not args.reuse:
        dump = SAVED / "MeshletVisibleDump.txt"
        if dump.exists():
            dump.unlink()
        r = run(BENCH_OUT / "placement", "c01_dump", cooked, f"stats.Meshlet.DumpVisible {dump.as_posix()}", shots=False, dumps=False,
                config=args.config)
        if r["rc"] != 0 or not dump.exists():
            print(f"c01 の可視リストが書けていない(rc {r['rc']}): {r['log']}", file=sys.stderr)
            return 1
        (SAVED / "MeshletVisibleDumpRequest.txt").write_text(f"cooked {cooked.as_posix()}\n", encoding="utf-8")
        exe = binaries(args.config) / "Zen-RendererTests.exe"
        out = subprocess.run([str(exe), "--gtest_also_run_disabled_tests", "--gtest_filter=MeshletErrorAttribution.DISABLED_VisibleDumpByAsset"],
                             cwd=exe.parent, capture_output=True, text=True, encoding="utf-8", errors="replace")
        print("\n".join(l for l in out.stdout.splitlines() if l.startswith("[visdump]")))
        if out.returncode != 0:
            print(out.stdout[-3000:], file=sys.stderr)
            return 1
    cam = [float(x) for x in CAMERA.split()[1:4]]
    names = {}
    with open(asset_csv, encoding="utf-8", errors="replace") as f:
        for row in csv.DictReader(f):
            names[row["guid"]] = row["name"]
    focal = 0.5 * SCREEN_HEIGHT / math.tan(math.radians(0.5 * FOV_Y_DEGREES))
    assets = {}
    with open(instance_csv, encoding="utf-8") as f:
        for row in csv.DictReader(f):
            if "m0" not in row:
                print("MeshletVisibleByInstance.csv にモデル行列の列が無い(Zen-RendererTests が古い)", file=sys.stderr)
                return 1
            m = [float(row[f"m{k}"]) for k in range(16)]
            local = to_local(m, cam)
            if local is None:
                continue
            c = [float(row["cx"]), float(row["cy"]), float(row["cz"])]
            dist = math.dist(c, cam)
            radius = float(row["radius"])
            a = assets.setdefault(row["guid"], {"name": names.get(row["guid"], "?"), "drawnTris": 0, "instances": []})
            tris = int(row["drawnTris"])
            a["drawnTris"] += tris
            a["instances"].append({"weight": tris, "local": local, "distance": dist, "scale": float(row["maxScale"]),
                                   "screenRadiusPx": focal * radius / dist if dist > 0 else 0.0})
    order = sorted(assets.items(), key=lambda kv: -kv[1]["drawnTris"])
    total = sum(a["drawnTris"] for _, a in order)
    if args.subset:
        wanted = {l.split()[1] for l in Path(args.subset).read_text(encoding="utf-8").splitlines() if l.startswith("asset ")}
        chosen = [kv for kv in order if kv[0] in wanted]
    else:
        chosen = order[:args.top]
    covered = sum(a["drawnTris"] for _, a in chosen)
    out_dir = Path(args.out)
    lines = [f"# c01 の主ビューで描いた三角形の多い順に {len(chosen)} 資産(全 {len(order)} 資産の三角形の {100 * covered / max(total, 1):.1f}%)。§60",
             "# place = c01 のインスタンスのカメラ位置を資産の空間へ戻したもの(重み = そのインスタンスが描いた三角形)", "views 6"]
    for hexid, a in chosen:
        safe = re.sub(r"\s+", "_", a["name"])
        lines.append(f"asset {hexid} auto {safe}")
        for inst in a["instances"]:
            x, y, z = inst["local"]
            lines.append(f"place {hexid} {inst['weight']} {x:.6f} {y:.6f} {z:.6f}")
    sample = out_dir / (f"{Path(args.subset).stem}_placed.txt" if args.subset else f"c01top{args.top}.txt")
    sample.write_text("\n".join(lines) + "\n", encoding="utf-8")
    summary = []
    for hexid, a in order:
        ds = sorted(i["distance"] for i in a["instances"])
        px = sorted(i["screenRadiusPx"] for i in a["instances"])
        summary.append({"guid": hexid, "name": a["name"], "drawnTris": a["drawnTris"], "instances": len(a["instances"]),
                        "distanceMin": ds[0], "distanceMedian": ds[len(ds) // 2], "distanceMax": ds[-1],
                        "scales": sorted({round(i["scale"], 3) for i in a["instances"]}),
                        "screenRadiusPxMedian": px[len(px) // 2]})
    (out_dir / "c01placement.json").write_text(json.dumps(summary, ensure_ascii=False, indent=1), encoding="utf-8")
    print(f"資産 {len(order)}・インスタンス {sum(len(a['instances']) for _, a in order)}・上位 {len(chosen)} 資産で三角形の {100 * covered / max(total, 1):.1f}%")
    print(f"出力: {sample} / {out_dir / 'c01placement.json'}")
    for s in summary[:10]:
        print(f"  {s['name'][:28]:28s} 三角形 {s['drawnTris']:>8,}・インスタンス {s['instances']:>4}・距離 {s['distanceMin']:.0f}..{s['distanceMedian']:.0f}..{s['distanceMax']:.0f} m"
              f"・画面の半径の中央値 {s['screenRadiusPxMedian']:.0f} px")
    return 0


if __name__ == "__main__":
    sys.exit(main())
