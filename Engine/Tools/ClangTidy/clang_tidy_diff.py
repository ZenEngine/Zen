#!/usr/bin/env python3
"""PR差分の「変更行だけ」に clang-tidy を掛けるランナー(LLVM の clang-tidy-diff.py 相当の最小版)。

標準入力に unified diff(`git diff -U0 <base>...HEAD`)を渡すと、変更された翻訳単位(.cpp 等)の
変更行のみを clang-tidy の -line-filter で解析する。findings があれば exit 1(= CI を赤くする)。

既存の負債は無視し、新しく書いた/触った行だけをゲートする。compile_commands.json は --build-path から読む。

例:
    git diff -U0 origin/main...HEAD | python clang_tidy_diff.py \
        --clang-tidy "<...>/clang-tidy.exe" --build-path Engine/Intermediate --extra-arg=-Qunused-arguments
"""
import argparse
import json
import os
import re
import subprocess
import sys
from collections import defaultdict


def parse_diff(diff_text):
    """unified diff から { 新ファイルパス: [[開始行, 終了行], ...] } を作る。"""
    ranges = defaultdict(list)
    current = None
    for line in diff_text.splitlines():
        header = re.match(r"^\+\+\+ (?:b/)?(.*)$", line)
        if header:
            path = header.group(1).strip()
            current = None if path == "/dev/null" else path
            continue
        hunk = re.match(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@", line)
        if hunk and current is not None:
            start = int(hunk.group(1))
            count = int(hunk.group(2)) if hunk.group(2) is not None else 1
            if count > 0:
                ranges[current].append([start, start + count - 1])
    return ranges


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--clang-tidy", required=True, help="clang-tidy 実行ファイルのパス")
    parser.add_argument("--build-path", required=True, help="compile_commands.json があるディレクトリ")
    parser.add_argument("--extra-arg", action="append", default=[], help="clang-tidy へ渡す追加引数")
    parser.add_argument("--ext", default=r"\.(cpp|cc|cxx)$", help="解析対象の翻訳単位拡張子(正規表現)")
    parser.add_argument("--checks", default=None, help="clang-tidy の -checks を上書き(未指定なら .clang-tidy に従う)")
    parser.add_argument("--whole-file", action="store_true", help="変更行に限定せず、変更ファイル全体を解析する")
    parser.add_argument("--report-only", action="store_true", help="findings があっても exit 0(ゲートせず報告のみ)")
    args = parser.parse_args()

    ranges = parse_diff(sys.stdin.read())
    ext_re = re.compile(args.ext, re.IGNORECASE)
    targets = {path: lines for path, lines in ranges.items() if ext_re.search(path)}

    if not targets:
        print("clang-tidy: 対象の変更(.cpp 等)はありません。")
        return 0

    had_findings = False
    for path, line_ranges in sorted(targets.items()):
        if not os.path.exists(path):
            continue  # 削除/リネーム後の旧名

        command = [args.clang_tidy, "-p", args.build_path]
        if args.checks:
            command.append("-checks=" + args.checks)
        if not args.whole_file:
            # 変更行のみへ診断を限定する(ファイル名は basename で照合。LLVM の clang-tidy-diff と同じ)。
            line_filter = json.dumps([{"name": os.path.basename(path), "lines": line_ranges}])
            command.append("-line-filter=" + line_filter)
        command += ["--extra-arg=" + extra for extra in args.extra_arg]
        command.append(path)

        print("::group::clang-tidy " + path)
        result = subprocess.run(command, capture_output=True, text=True)
        output = result.stdout + result.stderr
        sys.stdout.write(output)
        print("::endgroup::")

        # "file:line:col: warning:/error:" の形を findings とみなす(集計行 "N warnings generated" は除外)。
        if re.search(r": (warning|error): ", output):
            had_findings = True

    if had_findings:
        if args.report_only:
            print("::notice::clang-tidy が指摘を報告しました(report-only。ゲートはしません)。")
            return 0
        print("::error::clang-tidy が変更行に問題を検出しました。上のログを確認してください。")
        return 1

    print("clang-tidy: 指摘はありません。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
