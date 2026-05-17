#!/usr/bin/env python3
"""
update_reference.py
テスト画像を新しい参照画像（ゴールデン）として登録するスクリプト。
"""

import argparse
import shutil
import sys
from pathlib import Path


def main() -> int:
    parser = argparse.ArgumentParser(description="参照画像（ゴールデン）の更新スクリプト")
    parser.add_argument("--test-dir", required=True, help="テスト画像のディレクトリ")
    parser.add_argument("--reference-dir", required=True, help="参照画像の保存先ディレクトリ")
    parser.add_argument(
        "--filter",
        default="",
        help="更新するテスト名フィルター（空の場合は全件更新）",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="実際にはコピーせず、対象ファイルのみ表示する",
    )
    args = parser.parse_args()

    test_dir = Path(args.test_dir)
    reference_dir = Path(args.reference_dir)

    if not test_dir.exists():
        print(f"エラー: テストディレクトリが存在しません: {test_dir}", file=sys.stderr)
        return 1

    updated = 0
    skipped = 0
    for test_file in sorted(test_dir.rglob("*.png")):
        relative = test_file.relative_to(test_dir)
        test_name = str(relative.with_suffix("")).replace("\\", "/")

        if args.filter and args.filter not in test_name:
            skipped += 1
            continue

        dest = reference_dir / relative
        print(f"  {'[DRY-RUN] ' if args.dry_run else ''}更新: {relative}")

        if not args.dry_run:
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(test_file, dest)

        updated += 1

    print(f"\n更新: {updated}件, スキップ: {skipped}件")
    if args.dry_run:
        print("（DRY-RUN モード: ファイルは変更されていません）")

    return 0


if __name__ == "__main__":
    sys.exit(main())
