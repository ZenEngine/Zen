#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = ["numpy", "pillow"]
# ///
"""UE との差の測り直しの Zen 側(Docs/Design/MeshletCookQuality.md §64)。カメラごとに c01 のレベルを撮る。

カメラ(既定 samples/ue_cameras_zen.json = UE の cameras.json を build_gltf_scene.py と同じ式で直したもの)ごとに:
  ref        = 主ビュー T 0.125 の最終色・法線ビュー(参照)
  leafmask   = 葉の資産(Masked の材質の三角形)の画素(c01_lib.leaf_mask。T 0.8)
  k<k>       = 主ビュー T 0.8k の最終色・法線ビューと stats.Meshlet(三角形・Masked の三角形・クラスタ)
  occ0_k<k>  = 同じ T で遮蔽カリングを切った stats.Meshlet(r.VisBuffer.Occlusion 0。撮影なし)
出力 = <out>/<カメラ>/rows.json(k ごとの値と、参照に対する法線ビューの差: 全画素 / 葉の資産を除く)。UE との比は ue_gap_report.py。

例:
    uv run --system-certs --script Engine/Tools/MeshletBench/c01_gap.py --name a64 --cooked Samples/Sandbox/Saved/MeshletBench/c01/a60_base/Cooked
"""
import argparse
import json
import sys
from pathlib import Path

from bench_common import BENCH_OUT, SAMPLES_DIR
from c01_lib import leaf_mask, run


def diff_counts(a_png, b_png, exclude=None):
    import numpy as np
    from PIL import Image
    a = np.asarray(Image.open(a_png).convert("RGB")).astype(np.int16)
    b = np.asarray(Image.open(b_png).convert("RGB")).astype(np.int16)
    m = np.abs(a - b).max(axis=2)
    if exclude is not None:
        m = m[~exclude]
    return {"mean": float(m.mean()), "diff8": int((m > 8).sum()), "diff32": int((m > 32).sum()), "pixels": int(m.size)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True)
    parser.add_argument("--cooked", required=True)
    parser.add_argument("--cameras", default=str(SAMPLES_DIR / "ue_cameras_zen.json"))
    parser.add_argument("--only", default="", help="このカメラ名だけ(カンマ区切り)")
    parser.add_argument("--ks", default="0.5,0.7,1,1.4,2")
    args = parser.parse_args()
    cooked = Path(args.cooked).resolve()
    cams = json.load(open(args.cameras, encoding="utf-8"))
    only = {c for c in args.only.split(",") if c}
    ks = [float(k) for k in args.ks.split(",")]
    for cam in cams:
        if only and cam["name"] not in only:
            continue
        out = BENCH_OUT / "gap" / args.name / cam["name"]
        out.mkdir(parents=True, exist_ok=True)
        cs = cam["camera_set"]

        def cached(name, cvars, shots=True):
            path = out / f"{name}.json"
            if path.exists():
                return json.loads(path.read_text(encoding="utf-8"))
            r = run(out, name, cooked, cvars, shots=shots, dumps=False, camera=cs)
            path.write_text(json.dumps(r, ensure_ascii=False), encoding="utf-8")
            return r

        ref = cached("ref", "r.VisBuffer.LodPixelError 0.125")
        mask = leaf_mask(out, cooked, camera=cs)
        rows = []
        for k in ks:
            r = cached(f"k{k}", f"r.VisBuffer.LodPixelError {0.8 * k:.4f}")
            o = cached(f"occ0_k{k}", f"r.VisBuffer.LodPixelError {0.8 * k:.4f};r.VisBuffer.Occlusion 0", shots=False)
            st, so = r["stats"]["main.phase1"], o["stats"]["main.phase1"]
            row = {"k": k, "triangles": st["triangles"], "masked": st["maskedTriangles"], "clusters": st["clusters"],
                   "occ0Triangles": so["triangles"], "occ0Masked": so["maskedTriangles"], "occ0Clusters": so["clusters"],
                   "nrm": diff_counts(r["shots"]["nrm"], ref["shots"]["nrm"]),
                   "nrmNoLeaf": diff_counts(r["shots"]["nrm"], ref["shots"]["nrm"], exclude=mask),
                   "lit": diff_counts(r["shots"]["lit"], ref["shots"]["lit"]),
                   "litNoLeaf": diff_counts(r["shots"]["lit"], ref["shots"]["lit"], exclude=mask)}
            rows.append(row)
            print(cam["name"], json.dumps(row, ensure_ascii=False), flush=True)
        (out / "rows.json").write_text(json.dumps({"camera": cam, "leafPixels": int(mask.sum()), "rows": rows,
                                                   "refShots": ref["shots"]}, ensure_ascii=False, indent=1), encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
