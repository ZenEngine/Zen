#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""2 つの c01 の置き場を合成する(Docs/Design/MeshletCookQuality.md §59 の手順 2: Masked の資産だけ基準の cook に戻す)。

変種の置き場の Cooked をハードリンクで写し、一覧(1 行 1 GUID = cooked のファイル名)にあるメッシュの product だけ基準の置き場のものに差し替える。
変種の置き場は c01_cook.py --source <基準> で作ったもの(基準の cas の実体を全部持つ)であること = 差し替えた product の参照が解ける。
一覧は Zen-RendererTests の MeshletProxyMetric.DISABLED_ListMaskedMeshes が書く。

例:
    uv run --script Engine/Tools/MeshletBench/c01_compose.py --name honly_nomask --base <置き場 base> --variant <置き場 honly> \
        --list Samples/Sandbox/Saved/MeshletMaskedMeshes.txt
"""
import argparse
import json
import os
import sys
from pathlib import Path

from bench_common import BENCH_OUT


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True)
    parser.add_argument("--base", required=True)
    parser.add_argument("--variant", required=True)
    parser.add_argument("--list", required=True)
    parser.add_argument("--root", default=str(BENCH_OUT / "c01"))
    args = parser.parse_args()
    base = Path(args.base) / "Cooked"
    variant = Path(args.variant) / "Cooked"
    dst = Path(args.root) / args.name / "Cooked"
    (dst / "cas").mkdir(parents=True, exist_ok=True)
    linked = 0
    for src in variant.rglob("*"):
        if not src.is_file():
            continue
        d = dst / src.relative_to(variant)
        d.parent.mkdir(parents=True, exist_ok=True)
        if not d.exists():
            os.link(src, d)
            linked += 1
    replaced = missing = 0
    for line in Path(args.list).read_text(encoding="utf-8").splitlines():
        guid = line.strip()
        if not guid:
            continue
        src = base / f"{guid}.znasset"
        d = dst / f"{guid}.znasset"
        if not src.exists():
            missing += 1
            continue
        if d.exists():
            d.unlink()
        os.link(src, d)
        replaced += 1
    record = {"name": args.name, "base": str(base), "variant": str(variant), "linked": linked, "replaced": replaced, "missing": missing}
    (dst.parent / "compose.json").write_text(json.dumps(record, ensure_ascii=False, indent=1), encoding="utf-8")
    print(json.dumps(record, ensure_ascii=False))
    return 0 if missing == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
