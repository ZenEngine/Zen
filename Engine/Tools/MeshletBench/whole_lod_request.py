#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy"]
# ///
"""DAG の作り方の損と簡約器の損の切り分け(Docs/Design/MeshletCookQuality.md §65)の依頼を組み立てる。

1. 外のメッシュ(UE のフォールバックの glb。UE の書き出しの report.json の runs)を、代理が読む形式(u32 頂点数・u32 index 数・位置 3 + 法線 3 の float・
   u32 index)へ変換する。glb のノードの行列は掛ける(GLTFExporter の座標 = Zen が取り込んだ glTF と同じ空間)。
2. Samples/Sandbox/Saved/MeshletWholeLodRequest.txt を書く: 標本(asset / place 行。c01_placement.py --subset の出力)+ external 行。

対応表(--map)= {Zen の GUID: {"ue": UE のメッシュのパス, ...}}。UE のメッシュの短い名前で report.json を引く。

例:
    uv run --script Engine/Tools/MeshletBench/whole_lod_request.py --sample <標本> --map <対応表.json> --ue <UE の書き出しの置き場> --out <変換の置き場>
"""
import argparse
import json
import struct
import sys
from pathlib import Path

import numpy as np

from bench_common import SAVED

_CT = {5120: np.int8, 5121: np.uint8, 5122: np.int16, 5123: np.uint16, 5125: np.uint32, 5126: np.float32}
_NC = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}


def read_glb(path):
    data = Path(path).read_bytes()
    magic, _, length = struct.unpack_from("<III", data, 0)
    assert magic == 0x46546C67, path
    off, js, binc = 12, None, b""
    while off < length:
        clen, ctype = struct.unpack_from("<II", data, off)
        chunk = data[off + 8: off + 8 + clen]
        if ctype == 0x4E4F534A:
            js = json.loads(chunk.decode("utf-8"))
        else:
            binc = chunk
        off += 8 + clen
    return js, binc


def accessor(js, binc, i):
    a = js["accessors"][i]
    bv = js["bufferViews"][a["bufferView"]]
    dt = np.dtype(_CT[a["componentType"]])
    nc = _NC[a["type"]]
    start = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
    stride = bv.get("byteStride", 0) or dt.itemsize * nc
    cnt = a["count"]
    raw = np.frombuffer(binc, dtype=np.uint8, count=stride * (cnt - 1) + dt.itemsize * nc, offset=start)
    arr = np.lib.stride_tricks.as_strided(raw, shape=(cnt, dt.itemsize * nc), strides=(stride, 1)).copy()
    return arr.view(dt).reshape(cnt, nc).astype(np.float64 if dt == np.float32 else np.int64)


def node_matrices(js):
    def local(n):
        if "matrix" in n:
            return np.array(n["matrix"], dtype=np.float64).reshape(4, 4).T
        t = np.array(n.get("translation", [0, 0, 0]), dtype=np.float64)
        x, y, z, w = n.get("rotation", [0, 0, 0, 1])
        r = np.array([[1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
                      [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
                      [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
        s = np.array(n.get("scale", [1, 1, 1]), dtype=np.float64)
        m = np.eye(4)
        m[:3, :3] = r * s
        m[:3, 3] = t
        return m
    out = {}

    def walk(i, parent):
        m = parent @ local(js["nodes"][i])
        out[i] = m
        for c in js["nodes"][i].get("children", []):
            walk(c, m)
    scene = js["scenes"][js.get("scene", 0)]
    for root in scene["nodes"]:
        walk(root, np.eye(4))
    return out


def convert(glb, dst):
    js, binc = read_glb(glb)
    positions, normals, faces, base = [], [], [], 0
    for ni, m in node_matrices(js).items():
        node = js["nodes"][ni]
        if "mesh" not in node:
            continue
        nm = np.linalg.inv(m[:3, :3]).T
        for prim in js["meshes"][node["mesh"]]["primitives"]:
            at = prim["attributes"]
            p = accessor(js, binc, at["POSITION"])
            positions.append(p @ m[:3, :3].T + m[:3, 3])
            n = accessor(js, binc, at["NORMAL"]) @ nm.T if "NORMAL" in at else np.tile([0.0, 1.0, 0.0], (len(p), 1))
            normals.append(n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-20))
            idx = accessor(js, binc, prim["indices"]).reshape(-1) if "indices" in prim else np.arange(len(p))
            faces.append(idx + base)
            base += len(p)
    P = np.vstack(positions).astype(np.float32)
    N = np.vstack(normals).astype(np.float32)
    F = np.concatenate(faces).astype(np.uint32)
    with open(dst, "wb") as f:
        f.write(struct.pack("<II", len(P), len(F)))
        f.write(np.hstack([P, N]).astype(np.float32).tobytes())
        f.write(F.tobytes())
    return len(F) // 3


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--sample", required=True)
    parser.add_argument("--map", required=True)
    parser.add_argument("--ue", action="append", required=True, help="UE の書き出しの置き場(複数可。後に書いた方が優先)")
    parser.add_argument("--out", required=True)
    args = parser.parse_args()
    mapping = json.load(open(args.map, encoding="utf-8"))
    report = {}
    for ue in args.ue:
        path = Path(ue) / "report.json"
        if path.exists():
            for k, v in json.load(open(path, encoding="utf-8")).items():
                if v.get("runs") and "error" not in v:
                    report[k] = v
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    lines = [l for l in Path(args.sample).read_text(encoding="utf-8").splitlines() if l.strip()]
    externals = []
    for guid, info in mapping.items():
        short = info["ue"].split(".")[-1]
        rep = report.get(short)
        if not rep or "error" in rep:
            print(f"{info['zen']}: UE の書き出しが無い / 失敗", file=sys.stderr)
            continue
        for run in rep["runs"]:
            if not run.get("glb"):
                continue
            dst = out / f"{short}__{run['pct']:g}.bin"
            if not dst.exists():
                convert(run["glb"], dst)
            externals.append(f"external {guid} {dst.as_posix()}")
    (SAVED / "MeshletWholeLodRequest.txt").write_text("\n".join(lines + externals) + "\n", encoding="utf-8")
    print(f"資産 {sum(1 for l in lines if l.startswith('asset '))}・外のメッシュ {len(externals)} → {SAVED / 'MeshletWholeLodRequest.txt'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
