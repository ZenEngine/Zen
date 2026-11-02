#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy", "pillow"]
# ///
"""§65 の大きさの確かめ: 資産を 1 つずつ単体のレベルに置き、実際のランタイムで (a) DAG と (b) meshoptimizer / (bH) Hoppe / (c) UE の全体 1 回の
簡約の段々を描いて、同じ画質の三角形を比べる(Docs/Design/MeshletCookQuality.md §65)。

資産ごとに:
1. glTF を組む: 元(UE のソースの glb。UV あり = DAG の cook が本番に近い)と、各簡約の段(代理の dump / UE のフォールバックを変換した .bin)を
   視線に直交する面の格子に並べる(材質なし。法線ビューで比べるので法線マップは無いほうが公平)。
2. `zen level import-scene`(/Game/A65Tmp)→ `zen cook --cook-cache-dir`(専用の置き場)。
3. Zen-Entry で 1 run: 法線ビュー(viewmode 3)・r.AA 0・c01 で最も多く描いたインスタンスの視点(資産の空間のカメラ位置を各複製へ平行移動)。
   元の複製で T 0(参照)と T の掃引、簡約の各段は T 0(その形をそのまま描く)。各段 200 フレーム・stats.Meshlet 100 の後半の窓で三角形を読む。
4. 同じ画質 = 元の複製の T 0.8 の誤差(参照に対する法線の差の平均)。各簡約の段々からその誤差に要る三角形を補間する。

例:
    uv run --system-certs --script Engine/Tools/MeshletBench/single_level_check.py --name a65 --assets <hex,...> --sample <place 行のある標本>
        --dump <代理の dump の置き場> --ue-bins <whole_lod_request の --out> --ue <UE の書き出しの置き場>... --map <対応表>
"""
import argparse
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image

from bench_common import BENCH_OUT, SANDBOX, ZEN_DLL, binaries
from c01_lib import COMMON
from whole_lod_request import accessor, node_matrices, read_glb

FOV_Y = 58.7155
# 複製の並べ方: 視線に直交する面の格子(他の複製は視線から 50° 以上 = 画角の外。視野に入ると三角形の数が汚れる)。
# 間隔は視点の距離と資産の半径から決め、原点の近くに詰める(1 km 間隔で 10 km 先へ並べると像が横に ±1〜3 画素ずれ、離散 LOD の誤差に乗った)。
DAG_TS = [0.2, 0.4, 0.57, 0.8, 1.13, 1.6, 2.26, 3.2, 4.5, 6.4]
STEP = 200
STATS_RE = re.compile(r"\[MeshletStats\] (\d+)f avg main\.phase1: clusters (\d+) triangles (\d+)")


def load_bin(path):
    data = Path(path).read_bytes()
    nv, ni = struct.unpack_from("<II", data, 0)
    vd = np.frombuffer(data, dtype=np.float32, count=nv * 6, offset=8).reshape(nv, 6)
    idx = np.frombuffer(data, dtype=np.uint32, count=ni, offset=8 + nv * 24)
    return vd[:, :3].copy(), vd[:, 3:].copy(), None, idx.copy()


def load_source_glb(path):
    js, binc = read_glb(path)
    P, N, UV, F, base = [], [], [], [], 0
    for ni, m in node_matrices(js).items():
        node = js["nodes"][ni]
        if "mesh" not in node:
            continue
        nm = np.linalg.inv(m[:3, :3]).T
        for prim in js["meshes"][node["mesh"]]["primitives"]:
            at = prim["attributes"]
            p = accessor(js, binc, at["POSITION"])
            P.append(p @ m[:3, :3].T + m[:3, 3])
            if "NORMAL" in at:
                n = accessor(js, binc, at["NORMAL"]) @ nm.T
                N.append(n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-20))
            else:
                N.append(None)  # 法線の無い元(c01 の入力も同じ)= glTF にも書かず、Zen の取り込みに作らせる
            UV.append(accessor(js, binc, at["TEXCOORD_0"]) if "TEXCOORD_0" in at else np.zeros((len(p), 2)))
            idx = accessor(js, binc, prim["indices"]).reshape(-1)
            F.append(idx + base)
            base += len(p)
    normals = None if any(n is None for n in N) else np.vstack(N).astype(np.float32)
    return (np.vstack(P).astype(np.float32), normals, np.vstack(UV).astype(np.float32),
            np.concatenate(F).astype(np.uint32))


def write_gltf(path, meshes):
    """meshes = [(名前, P, N, UV or None, idx, 平行移動)]。1 メッシュ 1 ノード。"""
    blob = bytearray()
    js = {"asset": {"version": "2.0"}, "scenes": [{"nodes": []}], "nodes": [], "meshes": [], "accessors": [], "bufferViews": [], "buffers": []}

    def add(arr, target, comp, typ, minmax=False):
        nonlocal blob
        while len(blob) % 4:
            blob += b"\0"
        off = len(blob)
        blob += arr.tobytes()
        js["bufferViews"].append({"buffer": 0, "byteOffset": off, "byteLength": arr.nbytes, "target": target})
        acc = {"bufferView": len(js["bufferViews"]) - 1, "componentType": comp, "count": len(arr), "type": typ}
        if minmax:
            acc["min"] = arr.min(axis=0).tolist()
            acc["max"] = arr.max(axis=0).tolist()
        js["accessors"].append(acc)
        return len(js["accessors"]) - 1

    for name, P, N, UV, idx, t in meshes:
        attrs = {"POSITION": add(P, 34962, 5126, "VEC3", True)}
        if N is not None:
            attrs["NORMAL"] = add(N, 34962, 5126, "VEC3")
        if UV is not None:
            attrs["TEXCOORD_0"] = add(UV, 34962, 5126, "VEC2")
        ind = add(idx.astype(np.uint32), 34963, 5125, "SCALAR")
        js["meshes"].append({"name": name, "primitives": [{"attributes": attrs, "indices": ind}]})
        js["nodes"].append({"name": name, "mesh": len(js["meshes"]) - 1, "translation": list(t)})
        js["scenes"][0]["nodes"].append(len(js["nodes"]) - 1)
    binpath = Path(path).with_suffix(".bin")
    binpath.write_bytes(bytes(blob))
    js["buffers"].append({"uri": binpath.name, "byteLength": len(blob)})
    Path(path).write_text(json.dumps(js), encoding="utf-8")


ZEN = {"dll": ZEN_DLL}


def zen(*args, cache_dir=None):
    # subprocess は Git Bash を通らないので仮想パス(/Game/...)は書き換えられない。
    cmd = ["dotnet", str(ZEN["dll"]), "--project", str(SANDBOX / "Sandbox.znproj")]
    if cache_dir:
        cmd += ["--cook-cache-dir", str(cache_dir)]
    r = subprocess.run(cmd + list(args), capture_output=True, text=True, encoding="utf-8", errors="replace")
    return r.returncode, r.stdout + r.stderr


def camera_set(p, center, offset):
    f = np.array(center) - np.array(p)
    f = f / np.linalg.norm(f)
    yaw = math.degrees(math.atan2(-f[0], -f[2]))
    pitch = math.degrees(math.asin(max(-1.0, min(1.0, f[1]))))
    q = np.array(p) + np.array(offset)
    return f"camera.set {q[0]:.4f} {q[1]:.4f} {q[2]:.4f} {yaw:.4f} {pitch:.4f} {FOV_Y:.4f}"


def image_error(a, b):
    m = np.abs(a.astype(np.int16) - b.astype(np.int16)).max(axis=2)
    return float(m.mean()), int((m > 8).sum()), int((m > 32).sum())


def mask_shift(img, ref):
    """法線ビューの資産の型抜きを ref に合わせる整数のずれ(dx, dy)。複製の置き方の自己検査(0 でなければ位置がずれている)。"""
    bg = ref[0, 0].astype(np.int16)
    m0 = np.abs(ref.astype(np.int16) - bg).max(axis=2) > 8
    m1 = np.abs(img.astype(np.int16) - bg).max(axis=2) > 8
    ys, xs = np.nonzero(m0)
    if len(xs) == 0:
        return 0, 0
    y0, y1, x0, x1 = max(ys.min() - 8, 0), ys.max() + 9, max(xs.min() - 8, 0), xs.max() + 9
    a, b = m0[y0:y1, x0:x1].astype(np.float32), m1[y0:y1, x0:x1].astype(np.float32)
    best = None
    for dy in range(-3, 4):
        for dx in range(-3, 4):
            d = float(np.abs(np.roll(np.roll(b, dy, 0), dx, 1) - a)[4:-4, 4:-4].sum())
            if best is None or d < best[0] - 0.5 or (abs(d - best[0]) <= 0.5 and abs(dx) + abs(dy) < abs(best[1]) + abs(best[2])):
                best = (d, dx, dy)
    return best[1], best[2]


def grid_offsets(count, forward, spacing):
    """視線に直交する面の格子の点を、原点に近い順に count 個(原点 = 元の複製は除く)。"""
    f = np.asarray(forward, dtype=np.float64)
    f = f / np.linalg.norm(f)
    side = np.cross(f, [0.0, 1.0, 0.0])
    side = side / np.linalg.norm(side) if np.linalg.norm(side) > 1e-6 else np.array([1.0, 0.0, 0.0])
    up = np.cross(side, f)
    n = 1
    while (2 * n + 1) ** 2 - 1 < count:
        n += 1
    cells = sorted(((u, v) for u in range(-n, n + 1) for v in range(-n, n + 1) if (u, v) != (0, 0)), key=lambda c: (c[0] ** 2 + c[1] ** 2, c))
    return [tuple((spacing * (u * side + v * up)).tolist()) for u, v in cells[:count]]


def interp_tris(ladder, target):
    """ladder = [(三角形, 誤差)](三角形の多い順・先頭は誤差 0)。誤差 target に要る三角形(誤差で log 三角形を線形補間)。"""
    for i in range(len(ladder) - 1):
        (n0, e0), (n1, e1) = ladder[i], ladder[i + 1]
        if e0 <= target <= e1:
            if e1 == e0:
                return n0
            s = (target - e0) / (e1 - e0)
            return math.exp(math.log(n0) + s * (math.log(n1) - math.log(n0)))
    return float("nan")


def run_asset(info, hexid, work, P0, N0, UV0, F0, levels, pick, center, radius, forward=None):
    """1 つの視点で: glTF を組む → 取り込み → cook → 撮影 → 集計。失敗は None。
    forward = 視線(資産の空間)。None なら資産の中心を向く。"""
    work.mkdir(parents=True, exist_ok=True)
    weight, cam = pick
    distance = float(np.linalg.norm(np.array(cam) - center))
    spacing = 1.5 * distance + 3.0 * radius + 1.0
    aim = np.array(cam) + np.asarray(forward, dtype=np.float64) if forward is not None else center
    offsets = [(0.0, 0.0, 0.0)] + grid_offsets(len(levels), aim - np.array(cam), spacing)
    meshes = [("source", P0, N0, UV0, F0, offsets[0])]
    steps = [("ref", 0, 0.0, None)] + [(f"dag{t}", 0, t, None) for t in DAG_TS]
    for kind, (P, N, _, idx) in levels:
        i = len(meshes)
        meshes.append((f"{kind}_{len(idx) // 3}", P, N, None, idx, offsets[i]))
        steps.append((f"{kind}_{len(idx) // 3}", i, 0.0, kind))
    gltf = work / f"A65_{info['zen']}.gltf"
    write_gltf(gltf, meshes)
    level_name = f"PL_A65_{re.sub(r'[^A-Za-z0-9_]', '_', info['zen'])}"
    # 2. 取り込み・cook
    rc, log = zen("level", "import-scene", str(gltf.resolve()), "/Game/A65Tmp", "--name", level_name, "--replace", "--no-environment")
    (work / "import.log").write_text(log, encoding="utf-8")
    if rc != 0:
        print(f"{info['zen']}: 取り込み失敗 rc={rc}(import.log)", flush=True)
        return None
    cache = work / "cook"
    rc, log = zen("cook", f"/Game/A65Tmp/{level_name}.znasset", "--runtime", "--closure", cache_dir=cache)
    (work / "cook.log").write_text(log, encoding="utf-8")
    if rc != 0:
        print(f"{info['zen']}: cook 失敗 rc={rc}(cook.log)", flush=True)
        return None
    # 3. 撮影
    stamp = f"a65_{os.getpid()}_{int(time.time())}"
    cmd = [str(binaries("Profile") / "Zen-Entry.exe"), "--unattended", "--noeditorlink", f"--project={SANDBOX}", f"--level=/Game/A65Tmp/{level_name}",
           "--cvars=app.FixedDeltaSeconds=0.0166667", f"--cooked-dir={cache / 'Cooked'}", f"--exit-frame={10 + STEP * len(steps) + 20}",
           f"--exec-at=5:{COMMON};stats.Meshlet 100;viewport.viewmode 3;r.MaxFPS 0"]
    for j, (name, copy, t, kind) in enumerate(steps):
        start = 10 + STEP * j
        cmd.append(f"--exec-at={start}:{camera_set(cam, aim.tolist(), offsets[copy])};r.VisBuffer.LodPixelError {t}")
        cmd.append(f"--exec-at={start + 150}:TakeScreenShot {stamp}_{j}")
    with open(work / "run.log", "w", encoding="utf-8", errors="replace") as fp:
        rc = subprocess.run(cmd, stdout=fp, stderr=subprocess.STDOUT, timeout=3600).returncode
    text = (work / "run.log").read_text(encoding="utf-8", errors="replace")
    stats = [int(m.group(3)) for m in STATS_RE.finditer(text)]
    shots = {}
    for j in range(len(steps)):
        src = SANDBOX / "Saved" / "ScreenShots" / f"{stamp}_{j}.png"
        if src.exists():
            dst = work / f"{steps[j][0]}.png"
            shutil.move(str(src), dst)
            shots[j] = np.asarray(Image.open(dst).convert("RGB"))
    if 0 not in shots:
        print(f"{info['zen']}: 撮影できていない rc={rc}(run.log)", flush=True)
        return None
    # 4. 集計(stats の窓 k = フレーム 5+100k..。手順 j の後半の窓 = 2j+1)
    rows = []
    for j, (name, copy, t, kind) in enumerate(steps):
        tris = stats[2 * j + 1] if 2 * j + 1 < len(stats) else float("nan")
        err = image_error(shots[j], shots[0]) if j in shots else (float("nan"),) * 3
        shift = mask_shift(shots[j], shots[0]) if j in shots else (0, 0)
        rows.append({"name": name, "kind": kind or "dag", "t": t, "tris": tris, "mean": err[0], "diff8": err[1], "diff32": err[2], "shift": shift})
    shifted = [r["name"] for r in rows if r["kind"] != "dag" and r["shift"] != (0, 0) and r["mean"] < 0.1]
    if shifted:
        print(f"{info['zen']}: 像のずれた複製 {len(shifted)} 個({', '.join(shifted[:6])} …)= 置き方の精度。数を疑う", flush=True)
    dag = [r for r in rows if r["kind"] == "dag" and r["name"] != "ref"]
    ref_tris = rows[0]["tris"]
    if ref_tris > 1.02 * len(F0) // 3:
        print(f"{info['zen']}: 参照の三角形 {ref_tris} が元 {len(F0) // 3} より多い = 他の複製が視野に入っている(数が汚れる)", flush=True)
    q = next(r["mean"] for r in dag if r["t"] == 0.8)
    dag_tris = next(r["tris"] for r in dag if r["t"] == 0.8)
    res = {"a": dag_tris, "q": q, "lod0": ref_tris, "sourceTris": len(F0) // 3}
    for kind in ("meshopt", "hoppe", "ue"):
        ladder = [(ref_tris, 0.0)] + sorted(((r["tris"], r["mean"]) for r in rows if r["kind"] == kind), key=lambda x: -x[0])
        for i in range(1, len(ladder)):
            ladder[i] = (ladder[i][0], max(ladder[i][1], ladder[i - 1][1]))
        res[kind] = interp_tris(ladder, q)
    return {"result": res, "rows": rows, "camera": {"weight": weight, "position": cam, "distance": distance, "spacing": spacing},
            "shifted": shifted}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True)
    parser.add_argument("--assets", required=True, help="Zen の GUID(16 進)のカンマ区切り")
    parser.add_argument("--sample", required=True)
    parser.add_argument("--dump", required=True)
    parser.add_argument("--ue-bins", required=True)
    parser.add_argument("--ue", action="append", required=True)
    parser.add_argument("--map", required=True)
    parser.add_argument("--zen-dll", default=str(ZEN_DLL))
    parser.add_argument("--cameras", default="", help="資産ごとの視点の JSON({GUID: {position, forward}}・資産の空間)。ある資産は"
                        "その視点 1 つで撮る(別エンジンと同じカメラの向きにそろえるとき。無ければ place の重み最大の位置から中心を向く)")
    args = parser.parse_args()
    ZEN["dll"] = Path(args.zen_dll)
    mapping = json.load(open(args.map, encoding="utf-8"))
    report = {}
    for ue in args.ue:
        p = Path(ue) / "report.json"
        if p.exists():
            report.update({k: v for k, v in json.load(open(p, encoding="utf-8")).items() if v.get("runs")})
    places = {}
    for line in Path(args.sample).read_text(encoding="utf-8").splitlines():
        f = line.split()
        if len(f) == 6 and f[0] == "place":
            places.setdefault(f[1], []).append((float(f[2]), [float(x) for x in f[3:6]]))
    out_root = BENCH_OUT / "single" / args.name
    results = {}
    for hexid in args.assets.split(","):
        info = mapping[hexid]
        short = info["ue"].split(".")[-1]
        P0, N0, UV0, F0 = load_source_glb(report[short]["source_glb"])
        families = {"meshopt": [], "hoppe": [], "ue": []}
        for f in sorted(Path(args.dump).glob(f"{hexid}__*.bin")):
            kind = f.stem.split("__")[1]
            if kind in ("meshopt", "hoppe"):
                families[kind].append(f)
        for f in sorted(Path(args.ue_bins).glob(f"{short}__*.bin")):
            families["ue"].append(f)
        levels = [(kind, load_bin(f)) for kind, files in families.items() for f in files]
        # 視点の候補: c01 で最も多く描いたインスタンスから。T 0.8 で何も簡約されない(LOD0 のまま)なら比べられないので、
        # 距離が 1.5 倍以上の次の候補へ(重みの大きい順・最大 3 回)。
        fixed = json.load(open(args.cameras, encoding="utf-8")).get(hexid) if args.cameras else None
        if fixed is not None:
            if "matrix" in fixed:
                # インスタンスの回転・拡大(行ベクトル: 世界 = 資産 × A)を頂点へ焼き込み、カメラは世界の向き(ロールなし)で置く
                A = np.asarray(fixed["matrix"], dtype=np.float64)
                assert np.linalg.det(A) > 0, "鏡映のインスタンスは巻きの反転が要る(未対応)"
                inv_t = np.linalg.inv(A).T

                def bake(P, N):
                    Pb = (P.astype(np.float64) @ A).astype(np.float32)
                    if N is None:
                        return Pb, None
                    Nb = N.astype(np.float64) @ inv_t
                    return Pb, (Nb / np.maximum(np.linalg.norm(Nb, axis=1, keepdims=True), 1e-20)).astype(np.float32)
                P0, N0 = bake(P0, N0)
                levels = [(kind, (*bake(P, N), UV, idx)) for kind, (P, N, UV, idx) in levels]
            radius = float(np.linalg.norm(P0.max(axis=0) - P0.min(axis=0)) / 2)
            center = (P0.min(axis=0) + P0.max(axis=0)) / 2
            entry = run_asset(info, hexid, out_root / info["zen"] / "fixed", P0, N0, UV0, F0, levels, (0.0, fixed["position"]), center, radius,
                              forward=fixed["forward"])
            if entry is not None:
                results[info["zen"]] = entry
                print(info["zen"], json.dumps(entry["result"], ensure_ascii=False), flush=True)
                (out_root / "results.json").write_text(json.dumps(results, ensure_ascii=False, indent=1), encoding="utf-8")
            continue
        candidates = sorted(places[hexid], key=lambda x: -x[0])
        center = (P0.min(axis=0) + P0.max(axis=0)) / 2
        radius = float(np.linalg.norm(P0.max(axis=0) - P0.min(axis=0)) / 2)
        attempt, min_dist, entry = 0, 0.0, None
        while attempt < 3:
            pick = next((c for c in candidates if np.linalg.norm(np.array(c[1]) - center) >= min_dist), None)
            if pick is None:
                break
            entry = run_asset(info, hexid, out_root / info["zen"] / f"cam{attempt}", P0, N0, UV0, F0, levels, pick, center, radius)
            if entry is None or entry["result"]["a"] < 0.98 * entry["result"]["lod0"]:
                break
            print(f"{info['zen']}: 視点 {attempt} では T 0.8 でも LOD0 のまま(距離 {entry['camera']['distance']:.1f} m)。遠い視点へ", flush=True)
            min_dist = 1.5 * entry["camera"]["distance"]
            attempt += 1
        if entry is None:
            continue
        results[info["zen"]] = entry
        print(info["zen"], json.dumps(entry["result"], ensure_ascii=False), flush=True)
        (out_root / "results.json").write_text(json.dumps(results, ensure_ascii=False, indent=1), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
