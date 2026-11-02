#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""c01 の cook の交互 A/B(ABBA)。GPU 壁時計 = [GpuFrame](100 フレーム平均の区間値)のウォームアップ 2 区間を捨てた値の中央値。

run ごとに `予約 capacity=` を記録する(どの cook を読んだかの確認)。run の中の [GpuFrame] が一様に 1 ms 以上速い「速い状態」に入ることがある
(MeshletMultiMaterialClusters.md §9.1。原因未確認)ので、run ごとの中央値も出す。

例:
    uv run --script Engine/Tools/MeshletBench/c01_ab.py --name ab1 --a <置き場A>/Cooked --b <置き場B>/Cooked --rounds 4
"""
import argparse
import json
import statistics
import sys
from pathlib import Path

from bench_common import BENCH_OUT
from c01_lib import run


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True)
    parser.add_argument("--a", required=True)
    parser.add_argument("--b", required=True)
    parser.add_argument("--rounds", type=int, default=4)
    parser.add_argument("--frames", type=int, default=700)
    parser.add_argument("--cvars", default="", help="両方に当てる CVar")
    parser.add_argument("--cvars-a", default="", help="A だけに足す CVar(例: 同じ画質の k に合わせた LOD のしきい値)")
    parser.add_argument("--cvars-b", default="", help="B だけに足す CVar")
    parser.add_argument("--camera", default="", help="camera.set の行(既定 = c01。例: samples/ue_cameras_zen.json の camera_set)")
    args = parser.parse_args()
    out = BENCH_OUT / "ab" / args.name
    cooked = {"A": Path(args.a), "B": Path(args.b)}
    extra = {"A": args.cvars_a, "B": args.cvars_b}
    runs = []
    for i, label in enumerate(["A", "B", "B", "A"] * args.rounds):
        cvars = ";".join(c for c in (args.cvars, extra[label]) if c.strip())
        r = run(out, f"{i}_{label}", cooked[label], cvars, frames=args.frames, shots=False, dumps=False, frame_phases=True,
                **({"camera": args.camera} if args.camera else {}))
        r.update({"label": label, "index": i, "warm": r["gpu"][2:]})
        runs.append(r)
        print(label, i, "rc", r["rc"], "capacity", r["capacity"], "warm", r["warm"], flush=True)
    summary = {}
    for label in ("A", "B"):
        warm = [v for r in runs if r["label"] == label and r["rc"] == 0 for v in r["warm"]]
        per_run = [round(statistics.median(r["warm"]), 3) for r in runs if r["label"] == label and r["rc"] == 0 and r["warm"]]
        summary[label] = {"median": round(statistics.median(warm), 3) if warm else None, "perRunMedian": per_run,
                          "capacity": sorted({c for r in runs if r["label"] == label for c in r["capacity"]})}
    if summary["A"]["median"] and summary["B"]["median"]:
        summary["deltaBminusA"] = round(summary["B"]["median"] - summary["A"]["median"], 3)
    (out / "summary.json").write_text(json.dumps({"summary": summary, "runs": runs}, ensure_ascii=False, indent=1), encoding="utf-8")
    print(json.dumps(summary, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    sys.exit(main())
