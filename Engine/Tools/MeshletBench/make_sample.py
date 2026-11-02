#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""代理の物差しの資産の一覧を作る(Docs/Design/MeshletCookQuality.md §54.4: 変更が触る資産から等間隔に取る)。

2 つの cooked の置き場(例: 基準と変種の c01 の cook)で product の中身が違う資産のうち、元の資産が Samples/Sandbox/Assets にある
StaticMesh を、名前の順に等間隔で --count 個取る。--offset 0〜1 で間隔の中の位置をずらす(重ならない 2 つ目の標本 = 0.5)。距離は auto。

例:
    uv run --script Engine/Tools/MeshletBench/make_sample.py --a <置き場A>/Cooked --b <置き場B>/Cooked --count 60 --out sample.txt
"""
import argparse
import hashlib
import sys
import uuid
from pathlib import Path

from bench_common import SANDBOX


def digest(path: Path) -> str:
    return hashlib.md5(path.read_bytes()).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--a", required=True, help="cooked の置き場 A(.znasset が並ぶフォルダ)")
    parser.add_argument("--b", required=True, help="cooked の置き場 B")
    parser.add_argument("--count", type=int, default=60)
    parser.add_argument("--offset", type=float, default=0.0)
    parser.add_argument("--views", type=int, default=6)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()
    a, b = Path(args.a), Path(args.b)
    changed = []
    for pa in sorted(a.glob("*.znasset")):
        pb = b / pa.name
        if pb.is_file() and digest(pa) != digest(pb):
            changed.append(pa.stem)
    # 元の資産: ファイルの byte 16..32 = GUID(GUID 文字列の bytes_le と同じ並び)。
    index = {}
    for p in (SANDBOX / "Assets").rglob("*.znasset"):
        with open(p, "rb") as f:
            head = f.read(32)
        if len(head) == 32:
            index[head[16:32].hex()] = p
    pairs = []
    for g in changed:
        try:
            h = uuid.UUID(g).bytes_le.hex()
        except ValueError:
            continue
        if h in index:
            pairs.append((h, index[h].stem))
    if not pairs:
        print("元の資産が見つかる変更が無い", file=sys.stderr)
        return 2
    step = max(1, len(pairs) // args.count)
    start = min(step - 1, int(args.offset * step))
    pick = pairs[start::step][: args.count]
    lines = [f"# 代理の物差しの標本: {a} と {b} で product が違う資産 {len(pairs)} 個から等間隔に {len(pick)} 個(offset {args.offset})。距離 auto",
             f"views {args.views}"] + [f"asset {h} auto {name[:24]}" for h, name in pick]
    Path(args.out).write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"変更 {len(changed)}・元の資産あり {len(pairs)}・標本 {len(pick)} → {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
