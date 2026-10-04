#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""PR差分の「変更行だけ」に clang-tidy を掛けるランナー(LLVM の clang-tidy-diff.py 相当の最小版)。

`--base`(と任意の `--head`、既定 HEAD)から `<base>...<head>` の差分を自分で取り(Engine/Tools/Python/zen_diff.py)、
変更された翻訳単位(.cpp 等)の変更行のみを clang-tidy の -line-filter で解析する。
既存の負債は無視し、新しく書いた/触った行だけをゲートする。compile_commands.json は --build-path から読む。

終了コード:
    0 = 指摘なし(--report-only なら指摘があっても 0)
    1 = 指摘あり
    2 = ツールエラー(git の失敗・clang-tidy の解析失敗/異常終了・差分に出たファイルが無い)。--report-only でも 2。

解析失敗の判定(Docs/Design/Presubmit.md §3.3): `.clang-tidy` は WarningsAsErrors が空なので、指摘だけなら clang-tidy は
0 で終わる。よって非ゼロ終了は出力の中身にかかわらず解析失敗。0 終了でも `[clang-diagnostic-error]` があれば解析失敗。

例:
    uv run --script Engine/Tools/ClangTidy/clang_tidy_diff.py --base origin/main \
        --clang-tidy "<...>/clang-tidy.exe" --build-path Engine/Intermediate --extra-arg=-Qunused-arguments
"""
import argparse
import json
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "Python"))
import zen_diff  # noqa: E402

CLEAN, FINDINGS, FAILURE = "clean", "findings", "failure"

_ANALYSIS_FAILURE = re.compile(r"\[clang-diagnostic-error\]|Error while processing|Found compiler errors?")
_FINDING = re.compile(r": (?:warning|error): .*\[[\w.,-]+\]\s*$", re.MULTILINE)


def classify(returncode: int, output: str) -> str:
    if returncode != 0 or _ANALYSIS_FAILURE.search(output):
        return FAILURE
    if _FINDING.search(output):
        return FINDINGS
    return CLEAN


_CPP_SOURCE = re.compile(r"\.(?:c|cc|cpp|cxx|h|hh|hpp|hxx|inl|ixx)$", re.IGNORECASE)


def _worktree_mismatch(head: str, root: str) -> str:
    """作業ツリーが head と食い違う理由(一致なら空)。見るのは C/C++ のソースとヘッダだけ
    (Setup が tracked のツール exe を置き換える等、解析に関係しない差は無視する)。
    保証の外: .gitignore 済みの場所に置かれたヘッダが include の解決先を変える場合(依存物と区別できないため)。"""
    head_sha = zen_diff.git(["rev-parse", "--verify", head + "^{commit}"], root).strip()
    checked_out = zen_diff.git(["rev-parse", "--verify", "HEAD^{commit}"], root).strip()
    if head_sha != checked_out:
        return f"--head {head} は checkout 中の HEAD ではありません"
    def cpp_paths(output: bytes) -> list[str]:
        return [raw.decode("utf-8") for raw in output.split(b"\0") if raw and _CPP_SOURCE.search(raw.decode("utf-8"))]

    dirty = cpp_paths(zen_diff.git(["diff", "--name-only", "-z", "HEAD", "--"], root))
    # 未追跡(.gitignore で除外されていない)のヘッダは include の解決先を差し替えうる。
    # Setup が配置する依存物(Engine/Thirdparty 等)は .gitignore 済みなのでここには出ない。
    untracked = cpp_paths(zen_diff.git(["ls-files", "--others", "--exclude-standard", "-z"], root))
    for label, paths in (("未コミットの C/C++ の変更", dirty), ("未追跡の C/C++ ファイル", untracked)):
        if paths:
            shown = ", ".join(paths[:5]) + (" …" if len(paths) > 5 else "")
            return f"{label}があります({len(paths)} ファイル: {shown})"
    return ""


def main(argv=None, runner=subprocess.run) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--base", required=True, help="差分の基準リビジョン(PR なら base の sha)")
    parser.add_argument("--head", default="HEAD", help="差分の先端リビジョン(既定 HEAD)")
    parser.add_argument("--clang-tidy", required=True, help="clang-tidy 実行ファイルのパス")
    parser.add_argument("--build-path", required=True, help="compile_commands.json があるディレクトリ")
    parser.add_argument("--extra-arg", action="append", default=[], help="clang-tidy へ渡す追加引数")
    parser.add_argument("--ext", default=r"\.(cpp|cc|cxx)$", help="解析対象の翻訳単位拡張子(正規表現)")
    parser.add_argument("--checks", default=None, help="clang-tidy の -checks を上書き(未指定なら .clang-tidy に従う)")
    parser.add_argument("--whole-file", action="store_true", help="変更行に限定せず、変更ファイル全体を解析する")
    parser.add_argument("--report-only", action="store_true", help="指摘があっても exit 0(ゲートせず報告のみ。解析失敗は 2)")
    args = parser.parse_args(argv)

    try:
        root = zen_diff.repo_root(os.getcwd())
        changes = zen_diff.changes_range(args.base, args.head, root)
        # clang-tidy が解析するのは作業ツリー。差分の先端(--head)と同じ状態でなければ、行フィルタも結果も別物になる。
        mismatch = _worktree_mismatch(args.head, root)
        if mismatch:
            print(f"::error::clang-tidy: 解析する作業ツリーが --head と一致しません: {mismatch}")
            return 2
    except zen_diff.ToolError as error:
        print(f"::error::clang-tidy: 差分を取得できません: {error}")
        return 2

    ext_re = re.compile(args.ext, re.IGNORECASE)
    targets = {path: change for path, change in changes.items()
               if ext_re.search(path) and (change.ranges is None or change.ranges)}

    if not targets:
        print("clang-tidy: 対象の変更(.cpp 等)はありません。")
        return 0

    had_findings = False
    failures = []
    for path, change in sorted(targets.items()):
        full_path = os.path.join(root, path)
        if not os.path.exists(full_path):
            failures.append(f"{path}: 差分に出たファイルが作業ツリーにありません")
            continue

        command = [args.clang_tidy, "-p", args.build_path]
        if args.checks:
            command.append("-checks=" + args.checks)
        if not args.whole_file and change.ranges is not None:
            # 変更行のみへ診断を限定する(ファイル名は basename で照合。LLVM の clang-tidy-diff と同じ)。
            line_ranges = [[start, end] for start, end in change.ranges]
            line_filter = json.dumps([{"name": os.path.basename(path), "lines": line_ranges}])
            command.append("-line-filter=" + line_filter)
        command += ["--extra-arg=" + extra for extra in args.extra_arg]
        command.append(full_path)

        print("::group::clang-tidy " + path)
        try:
            result = runner(command, capture_output=True, text=True, encoding="utf-8", errors="replace", cwd=root)
        except OSError as error:
            print("::endgroup::")
            failures.append(f"{path}: clang-tidy を起動できません: {error}")
            continue
        output = (result.stdout or "") + (result.stderr or "")
        sys.stdout.write(output)
        print("::endgroup::")

        verdict = classify(result.returncode, output)
        if verdict == FAILURE:
            failures.append(f"{path}: clang-tidy の解析に失敗しました(終了コード {result.returncode})")
        elif verdict == FINDINGS:
            had_findings = True

    if failures:
        for failure in failures:
            print("::error::" + failure)
        return 2

    if had_findings:
        if args.report_only:
            print("::notice::clang-tidy が指摘を報告しました(report-only。ゲートはしません)。")
            return 0
        print("::error::clang-tidy が変更行に問題を検出しました。上のログを確認してください。")
        return 1

    print("clang-tidy: 指摘はありません。")
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.exit(main())
