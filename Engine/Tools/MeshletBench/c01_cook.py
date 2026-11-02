#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""c01 の閉包を変種で cook する(運用中の Cooked は触らない。Docs/Design/MeshletMultiMaterialClusters.md §9.1)。

置き場 <out>/<名前> を作り、供給元(既定 Samples/Sandbox/Intermediate)の派生キャッシュの記録を写し、Cooked/cas をハードリンクする
(内容アドレスで不変なので共有して安全。cook は新しい実体を置き場へ書くだけ)。その後 zen.dll で PL_Venice を --runtime --closure で cook する。
変種の印は MeshletBuildOptions の ApplyMeshletBuildVariant(先頭が "-" なら印なし = 既定)。

例:
    uv run --script Engine/Tools/MeshletBench/c01_cook.py --name base --variant C0.5
    uv run --script Engine/Tools/MeshletBench/c01_cook.py --name full --variant C0.5+G16+GC+GG+H+HWD+EN0.25 --source <置き場 base>
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

from bench_common import BENCH_OUT, SANDBOX, ZEN_DLL


def setup(dst: Path, src: Path) -> str:
    (dst / "Cooked" / "cas").mkdir(parents=True, exist_ok=True)
    copied = 0
    src_dc, dst_dc = src / "DerivedCache", dst / "DerivedCache"
    for root, _, files in os.walk(src_dc):
        rel = Path(root).relative_to(src_dc)
        (dst_dc / rel).mkdir(parents=True, exist_ok=True)
        for f in files:
            d = dst_dc / rel / f
            if not d.exists():
                shutil.copy2(Path(root) / f, d)
                copied += 1
    linked = 0
    for s in (src / "Cooked" / "cas").iterdir():
        d = dst / "Cooked" / "cas" / s.name
        if s.is_file() and not d.exists():
            os.link(s, d)
            linked += 1
    return f"派生キャッシュの記録 {copied} 件を写し、cas {linked} 件をハードリンク"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True)
    parser.add_argument("--variant", required=True, help="変種の印('-' = 印なし)")
    parser.add_argument("--root", default=str(BENCH_OUT / "c01"), help="置き場の親(既定 Samples/Sandbox/Saved/MeshletBench/c01)")
    parser.add_argument("--source", default=str(SANDBOX / "Intermediate"), help="記録と cas の供給元(置き場か Samples/Sandbox/Intermediate)")
    parser.add_argument("--zen-dll", default=str(ZEN_DLL),
                        help="cook に使う zen.dll(既定 = ZenEditor.CLI の Debug 出力。そこが他のプロセスにロックされてビルドできないときに、"
                             "別の出力先 -p:BaseOutputPath=... へビルドしたものを指す)")
    args = parser.parse_args()
    dst = Path(args.root) / args.name
    print(setup(dst, Path(args.source)))
    zen_dll = Path(args.zen_dll)
    if not zen_dll.is_file():
        print(f"zen.dll が無い: {zen_dll}", file=sys.stderr)
        return 2
    cmd = ["dotnet", str(zen_dll), "--project", str(SANDBOX / "Sandbox.znproj"), "--cook-cache-dir", str(dst)]
    if args.variant != "-":
        cmd += ["--meshlet-variant", args.variant]
    cmd += ["cook", "/Game/VeniceAll/PL_Venice.znasset", "--runtime", "--closure"]
    start = time.time()
    with open(dst / "cook.log", "w", encoding="utf-8", errors="replace") as log:
        rc = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT).returncode
    seconds = time.time() - start
    last = (dst / "cook.log").read_text(encoding="utf-8", errors="replace").strip().splitlines()[-1:] or [""]
    cooked = dst / "Cooked"
    size = sum(p.stat().st_size for p in cooked.rglob("*") if p.is_file())
    record = {"name": args.name, "variant": args.variant, "rc": rc, "seconds": round(seconds, 1), "cookedBytes": size, "last": last[0]}
    (dst / "cook_result.json").write_text(json.dumps(record, ensure_ascii=False, indent=1), encoding="utf-8")
    print(json.dumps(record, ensure_ascii=False))
    return 0 if rc == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
