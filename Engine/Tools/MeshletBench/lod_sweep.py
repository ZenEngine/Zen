#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy", "pillow"]
# ///
"""距離と向きを振った単体の比較の Zen 側(Docs/Design/MeshletCookQuality.md §67)。資産を 1 つだけ置き、視点ごとに
DAG の T の段々と、全体 1 回の簡約(meshoptimizer の段。MeshletProxyMetric.DISABLED_WholeLodCompare の dump)を同じ起動で描く。

視点 = 画面上の半径(px)× 向き。半径 r の距離 = 焦点距離(px)× 境界球の半径 ÷ r。向き = 水平の薄い軸から 0° / 45° / 80°(真横に近い)、
見下ろし 10°。境界球 = 元の頂点の中心からの最大距離。
複製(全体 1 回の段)は上下に積む(どの向きでも視線から 80° 前後 = 画角の外。間隔は最も遠い視点の距離から決める)。
各手順は 120 フレーム(stats.Meshlet 60 の後半の窓 = 2j+1)。Zen-Entry のコマンド行の長さに収めるため、視点を数個ずつに分けて起動する。

出力 = Saved/MeshletBench/sweep/<名前>/<資産>/rows.json(視点ごとに参照 T 0 との法線の差・三角形・型抜きのずれ)と views.json
(視点の資産空間の位置と向き = UE 側へ渡す)。

例:
    uv run --system-certs --script Engine/Tools/MeshletBench/lod_sweep.py --name a67 --assets <GUID,...> --dump <meshopt の段の置き場>
        --ue <UE の書き出しの置き場>... --map <対応表>
"""
import argparse
import json
import math
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image

from bench_common import BENCH_OUT, SANDBOX, ZEN_DLL, binaries
from c01_lib import COMMON
from single_level_check import ZEN, camera_set, image_error, load_bin, load_source_glb, mask_shift, write_gltf, zen

FOV_Y = 58.7155
FOCAL = 540.0 / math.tan(math.radians(FOV_Y / 2.0))
RADII_PX = [25, 50, 100, 200, 400, 800]
AZIMUTHS = [0, 45, 80]
ELEVATION = 10.0
DAG_TS = [0.25, 0.5, 1.0, 2.0, 4.0, 8.0]
STEP = 120
WINDOW = 60
MAX_STEPS_PER_RUN = 90
STATS_RE = re.compile(r"\[MeshletStats\] (\d+)f avg main\.phase1: clusters (\d+) triangles (\d+)")


def views_of(P):
    """資産の空間(glTF の座標・Y 上)の視点の一覧。"""
    lo, hi = P.min(axis=0), P.max(axis=0)
    center = (lo + hi) / 2
    radius = float(np.linalg.norm(P - center, axis=1).max())
    ext = hi - lo
    thin = np.array([1.0, 0.0, 0.0]) if ext[0] <= ext[2] else np.array([0.0, 0.0, 1.0])
    other = np.array([0.0, 0.0, 1.0]) if thin[0] else np.array([1.0, 0.0, 0.0])
    out = []
    for az in AZIMUTHS:
        h = math.cos(math.radians(az)) * thin + math.sin(math.radians(az)) * other
        el = math.radians(ELEVATION)
        to_camera = math.cos(el) * h + np.array([0.0, math.sin(el), 0.0])
        for r in RADII_PX:
            dist = FOCAL * radius / r
            pos = center + to_camera * dist
            out.append({"name": f"r{r}_a{az}", "radiusPx": r, "azimuth": az, "distance": dist, "position": pos.tolist(),
                        "forward": (-to_camera).tolist(), "center": center.tolist(), "boundRadius": radius})
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True)
    parser.add_argument("--assets", required=True, help="Zen の GUID(16 進)のカンマ区切り")
    parser.add_argument("--dump", required=True, help="<GUID>__meshopt__<三角形>.bin の置き場")
    parser.add_argument("--ue", action="append", required=True, help="UE の書き出しの置き場(source_glb = 元の形)")
    parser.add_argument("--map", required=True)
    parser.add_argument("--zen-dll", default=str(ZEN_DLL))
    parser.add_argument("--ue-bins", default="", help="UE の全体 1 回の段(<UE のメッシュの短い名前>__<割合>.bin)の置き場。あれば同じ視点で描く(kind = ue)")
    parser.add_argument("--only-views", default="", help="この視点の名前だけ(カンマ区切り。例 r25_a0,r50_a45)")
    parser.add_argument("--kinds", default="meshopt", help="dump の段の種類(カンマ区切り。例 meshopt,prune,noattr,sloppy,hoppe)")
    parser.add_argument("--max-fraction", type=float, default=1.0, help="三角形が LOD0 のこの割合以下の段だけ描く(複製の数を抑える)")
    parser.add_argument("--views-json", default="", help="資産ごとの視点({GUID: [{name, position, forward}]}・資産の空間)。あれば向きの掃引の代わりに使う"
                        "(例: c01 のインスタンスのカメラを資産の空間へ戻したもの)")
    parser.add_argument("--variant", default="", help="cook の変種の印(--meshlet-variant。例 H+HWD)。DAG の段々がこの変種の cook になる")
    parser.add_argument("--separate-kinds", action="store_true", help="段の種類ごとに別のレベルにする(1 レベルの複製を少なく = 原点の近くに保つ)")
    args = parser.parse_args()
    ZEN["dll"] = Path(args.zen_dll)
    mapping = json.load(open(args.map, encoding="utf-8"))
    report = {}
    for ue in args.ue:
        p = Path(ue) / "report.json"
        if p.exists():
            report.update({k: v for k, v in json.load(open(p, encoding="utf-8")).items() if v.get("runs")})
    out_root = BENCH_OUT / "sweep" / args.name
    for hexid in args.assets.split(","):
        info = mapping[hexid]
        short = info["ue"].split(".")[-1]
        work = out_root / info["zen"]
        work.mkdir(parents=True, exist_ok=True)
        P0, N0, UV0, F0 = load_source_glb(report[short]["source_glb"])
        views = views_of(P0.astype(np.float64))
        if args.views_json:
            given = json.load(open(args.views_json, encoding="utf-8")).get(hexid, [])
            if not given:
                print(f"{info['zen']}: 視点が無いので飛ばす", flush=True)
                continue
            lo, hi = P0.min(axis=0).astype(np.float64), P0.max(axis=0).astype(np.float64)
            center = (lo + hi) / 2
            radius = float(np.linalg.norm(P0.astype(np.float64) - center, axis=1).max())
            views = [{"name": v["name"], "position": v["position"], "forward": v["forward"], "center": center.tolist(), "boundRadius": radius,
                      "distance": float(np.linalg.norm(np.array(v["position"]) - center)), "radiusPx": None, "azimuth": None, "weight": v.get("weight")}
                     for v in given]
        if args.only_views:
            keep = set(args.only_views.split(","))
            views = [v for v in views if v["name"] in keep]
        (work / "views.json").write_text(json.dumps(views, indent=1), encoding="utf-8")
        levels = []
        limit = args.max_fraction * (len(F0) // 3)
        for kind in args.kinds.split(","):
            for f in sorted(Path(args.dump).glob(f"{hexid}__{kind}__*.bin"), key=lambda f: -int(f.stem.split("__")[2])):
                if int(f.stem.split("__")[2]) <= limit:
                    levels.append((kind, load_bin(f)))
        if args.ue_bins:
            for f in sorted(Path(args.ue_bins).glob(f"{short}__*.bin"), key=lambda f: -float(f.stem.split("__")[1])):
                level = load_bin(f)
                if len(level[3]) // 3 <= limit:
                    levels.append(("ue", level))
        # 複製を上下 1 列に積む(間隔 = 最も遠い視点の距離 × 1.5 + 半径 × 4。どの向きでも視線から 80° 前後 = 画角の外)。
        # §68: 1 列に 80 個積むと 2〜3 km 先の複製で法線の差が増えた(整数画素のずれ検査に掛からない画素未満の揺れ)= 後ろの種類ほど不利。
        # 格子に詰める案は遠い視点で横の複製が画角に入った(三角形が汚れた)。--separate-kinds で種類ごとに別のレベルにして 1 列を短く保つ。
        radius = views[0]["boundRadius"]
        spacing = 1.5 * max(v["distance"] for v in views) + 4.0 * radius
        if args.separate_kinds:
            kinds_in_order = []
            for kind, _ in levels:
                if kind not in kinds_in_order:
                    kinds_in_order.append(kind)
            groups = [(kind, [lv for lv in levels if lv[0] == kind]) for kind in kinds_in_order]
        else:
            groups = [("all", levels)]
        all_rows = {}
        for gi, (gname, glevels) in enumerate(groups):
            offsets = [(0.0, 0.0, 0.0)] + [(0.0, spacing * ((i + 2) // 2) * (1 if i % 2 == 0 else -1), 0.0) for i in range(len(glevels))]
            meshes = [("source", P0, N0, UV0, F0, offsets[0])]
            # 参照(元の T 0)は各グループで撮る(差の基準)。DAG の段々は最初のグループだけ
            steps_per_view = [("ref", 0, 0.0)] + ([(f"dag{t}", 0, t) for t in DAG_TS] if gi == 0 else [])
            for i, (kind, (P, N, _, idx)) in enumerate(glevels):
                meshes.append((f"{kind}_{len(idx) // 3}", P, N, None, idx, offsets[i + 1]))
                steps_per_view.append((f"{kind}_{len(idx) // 3}", i + 1, 0.0))
            suffix = "" if len(groups) == 1 else f"_{gname}"
            gltf = work / f"S67_{info['zen']}{suffix}.gltf"
            write_gltf(gltf, meshes)
            level_name = f"PL_S67_{re.sub(r'[^A-Za-z0-9_]', '_', info['zen'])}{suffix}"
            rc, log = zen("level", "import-scene", str(gltf.resolve()), "/Game/A65Tmp", "--name", level_name, "--replace", "--no-environment")
            (work / f"import{suffix}.log").write_text(log, encoding="utf-8")
            if rc != 0:
                print(f"{info['zen']}{suffix}: 取り込み失敗 rc={rc}", flush=True)
                continue
            cache = work / f"cook{suffix}"
            variant_args = ["--meshlet-variant", args.variant] if args.variant else []
            rc, log = zen(*variant_args, "cook", f"/Game/A65Tmp/{level_name}.znasset", "--runtime", "--closure", cache_dir=cache)
            (work / f"cook{suffix}.log").write_text(log, encoding="utf-8")
            if rc != 0:
                print(f"{info['zen']}{suffix}: cook 失敗 rc={rc}", flush=True)
                continue
            per_run = max(1, MAX_STEPS_PER_RUN // len(steps_per_view))
            for chunk in range(0, len(views), per_run):
                vs = views[chunk:chunk + per_run]
                steps = [(v, st) for v in vs for st in steps_per_view]
                stamp = f"s67_{os.getpid()}_{int(time.time())}"
                cmd = [str(binaries("Profile") / "Zen-Entry.exe"), "--unattended", "--noeditorlink", f"--project={SANDBOX}",
                       f"--level=/Game/A65Tmp/{level_name}", "--cvars=app.FixedDeltaSeconds=0.0166667", f"--cooked-dir={cache / 'Cooked'}",
                       f"--exit-frame={10 + STEP * len(steps) + 20}", f"--exec-at=5:{COMMON};stats.Meshlet {WINDOW};viewport.viewmode 3;r.MaxFPS 0"]
                for j, (v, (name, copy, t)) in enumerate(steps):
                    start_frame = 10 + STEP * j
                    aim = (np.array(v["position"]) + np.array(v["forward"])).tolist()
                    cmd.append(f"--exec-at={start_frame}:{camera_set(v['position'], aim, offsets[copy])};r.VisBuffer.LodPixelError {t}")
                    cmd.append(f"--exec-at={start_frame + 110}:TakeScreenShot {stamp}_{j}")
                runlog = work / f"run{suffix}{chunk // per_run}.log"
                with open(runlog, "w", encoding="utf-8", errors="replace") as fp:
                    rc = subprocess.run(cmd, stdout=fp, stderr=subprocess.STDOUT, timeout=3600).returncode
                stats = [int(m.group(3)) for m in STATS_RE.finditer(runlog.read_text(encoding="utf-8", errors="replace"))]
                shots = {}
                for j, (v, (name, copy, t)) in enumerate(steps):
                    src = SANDBOX / "Saved" / "ScreenShots" / f"{stamp}_{j}.png"
                    if src.exists():
                        dst = work / "shots" / v["name"] / f"{name}{'_' + gname if (name == 'ref' and gi > 0) else ''}.png"
                        dst.parent.mkdir(parents=True, exist_ok=True)
                        shutil.move(str(src), dst)
                        shots[j] = np.asarray(Image.open(dst).convert("RGB"))
                for vi, v in enumerate(vs):
                    base = vi * len(steps_per_view)
                    if base not in shots:
                        print(f"{info['zen']}{suffix} {v['name']}: 参照が撮れていない rc={rc}", flush=True)
                        continue
                    rows = all_rows.setdefault(v["name"], [])
                    for k, (name, copy, t) in enumerate(steps_per_view):
                        if gi > 0 and name == "ref":
                            continue
                        j = base + k
                        tris = stats[2 * j + 1] if 2 * j + 1 < len(stats) else None
                        err = image_error(shots[j], shots[base]) if j in shots else (None, None, None)
                        shift = mask_shift(shots[j], shots[base]) if j in shots else None
                        rows.append({"name": name, "kind": "dag" if copy == 0 else name.split("_")[0], "t": t, "tris": tris, "mean": err[0],
                                     "diff8": err[1], "diff32": err[2], "shift": shift, "group": gname})
                print(f"{info['zen']}{suffix} 視点 {chunk + len(vs)}/{len(views)} rc={rc}", flush=True)
        (work / "rows.json").write_text(json.dumps({"views": views, "rows": all_rows, "spacing": spacing, "groups": [g[0] for g in groups]}, indent=1),
                                        encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
