#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""c01 の置き場で、cook がその回に書いた cooked の大きさ(メッシュのデータの目安。Docs/Design/MeshletCookQuality.md §58)。

c01_cook.py の置き場は、供給元の実体をハードリンクで持ち込み(更新時刻は元のまま)、cook は変わった product の実体だけを新しく書く。
cook_result.json の終了時刻 − 所要時間 = 開始時刻より後に更新された Cooked/ のファイルの合計 = この cook が書いた分。
変種の置き場を基準の置き場から作ると、マテリアル・テクスチャは記録から戻るので、書いた分 = メッシュ(と閉包の product の表)。

例:
    uv run --script Engine/Tools/MeshletBench/c01_size.py <置き場> [<置き場> ...]
"""
import json
import sys
from pathlib import Path

import bench_common  # noqa: F401  (出力を UTF-8 に)


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    for d in sys.argv[1:]:
        root = Path(d)
        record = json.loads((root / "cook_result.json").read_text(encoding="utf-8"))
        end = (root / "cook_result.json").stat().st_mtime
        start = end - float(record["seconds"]) - 1.0
        written = [p for p in (root / "Cooked").rglob("*") if p.is_file() and p.stat().st_mtime >= start]
        total = sum(p.stat().st_size for p in written)
        cas = sum(p.stat().st_size for p in written if p.parent.name == "cas")
        print(f"{root.name}: cook {record['seconds']} 秒・書いたファイル {len(written)} 個 {total / 2**20:,.1f} MiB(うち cas {cas / 2**20:,.1f} MiB)・変種 {record['variant']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
