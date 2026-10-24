# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""git の差分から「どのファイルのどの行が変わったか」を取る共通モジュール(presubmit / clang_tidy_diff が使う)。

契約(Docs/Design/Presubmit.md §3.3 / §4.2):
- git は `-c core.quotePath=false` で呼び、それでも引用されるパス(引用符・`\\`・制御文字を含む名前)は C 形式の
  エスケープを復元する。日本語・空白を含むパスを取りこぼさない。
- git の失敗は ToolError。空の出力 = 変更なし、と区別する(黙って成功にしない)。
- 削除されたファイルは対象にしない。リネームは新しい名前で、変わった行だけを返す。
- 行範囲が取れないファイル(git がバイナリとみなした・未追跡の新規)は ranges=None = ファイル全体。
"""
from __future__ import annotations

import dataclasses
import os
import re
import subprocess


class ToolError(Exception):
    """git が無い・リビジョンが解決できない・出力が壊れている等。呼び出し側は終了コード 2 にする。"""


@dataclasses.dataclass(frozen=True)
class FileChange:
    path: str  # リポジトリ相対。区切りは '/'
    status: str  # git の状態文字(A/M/R/C/T/U)。未追跡は '?'
    ranges: tuple[tuple[int, int], ...] | None  # 変わった行の [開始, 終了](1 始まり・両端含む)。None = ファイル全体

    def contains(self, line: int) -> bool:
        if self.ranges is None:
            return True
        return any(start <= line <= end for start, end in self.ranges)


def git(args: list[str], cwd: str) -> bytes:
    command = ["git", "-c", "core.quotePath=false", *args]
    try:
        result = subprocess.run(command, cwd=cwd, capture_output=True)
    except FileNotFoundError as error:
        raise ToolError("git が見つかりません(PATH を確認)") from error
    if result.returncode != 0:
        message = result.stderr.decode("utf-8", errors="replace").strip()
        raise ToolError(f"git {' '.join(args)} が失敗しました(終了コード {result.returncode}): {message}")
    return result.stdout


def repo_root(cwd: str) -> str:
    return os.path.normpath(git(["rev-parse", "--show-toplevel"], cwd).decode("utf-8").strip())


_ESCAPES = {"a": 7, "b": 8, "t": 9, "n": 10, "v": 11, "f": 12, "r": 13, '"': 34, "\\": 92}


def unquote_git_path(text: str) -> str:
    """git が `"..."` で囲んで出すパス(C 形式のエスケープ。8 進は UTF-8 のバイト)を元に戻す。囲みが無ければそのまま。"""
    if len(text) < 2 or not (text.startswith('"') and text.endswith('"')):
        return text
    body = text[1:-1]
    out = bytearray()
    i = 0
    while i < len(body):
        c = body[i]
        if c != "\\":
            out += c.encode("utf-8")
            i += 1
            continue
        if i + 1 >= len(body):
            raise ToolError(f"git の引用パスが壊れています: {text}")
        n = body[i + 1]
        if n in _ESCAPES:
            out.append(_ESCAPES[n])
            i += 2
        elif re.fullmatch(r"[0-7]{3}", body[i + 1:i + 4] or ""):
            out.append(int(body[i + 1:i + 4], 8))
            i += 4
        else:
            raise ToolError(f"git の引用パスに未知のエスケープがあります: {text}")
    try:
        return out.decode("utf-8")
    except UnicodeDecodeError as error:
        raise ToolError(f"git のパスが UTF-8 ではありません: {text}") from error


_HUNK = re.compile(rb"^@@ -\d+(?:,(\d+))? \+(\d+)(?:,(\d+))? @@")


def parse_unified_diff(data: bytes) -> dict[str, list[tuple[int, int]]]:
    """`git diff -U0` の出力から {新パス: [(開始, 終了), ...]} を作る。

    hunk の中身は行数を数えて読み飛ばす(`++ x` を足した行は `+++ x` と出るので、ヘッダと取り違えないため)。
    """
    ranges: dict[str, list[tuple[int, int]]] = {}
    current: str | None = None
    seen_header = False  # この "diff --git" の塊で "+++ " を読んだか(削除は "+++ /dev/null" で current=None のまま)
    lines = data.split(b"\n")
    i = 0
    while i < len(lines):
        line = lines[i].rstrip(b"\r")
        i += 1
        if line.startswith(b"diff --git "):
            current = None
            seen_header = False
            continue
        if line.startswith(b"+++ "):
            # 空白を含む名前には git が末尾にタブを付ける(GNU diff 互換)。
            name = line[4:].decode("utf-8", errors="strict").rstrip("\t")
            name = unquote_git_path(name)
            seen_header = True
            if name == "/dev/null":
                current = None
            else:
                if not name.startswith("b/"):
                    raise ToolError(f"差分の新パスに b/ 接頭辞がありません: {name}")
                current = name[2:]
                ranges.setdefault(current, [])
            continue
        hunk = _HUNK.match(line)
        if hunk:
            old_count = int(hunk.group(1)) if hunk.group(1) is not None else 1
            start = int(hunk.group(2))
            new_count = int(hunk.group(3)) if hunk.group(3) is not None else 1
            if not seen_header:
                raise ToolError("差分の hunk がファイルヘッダより前にあります")
            # 中身を種類ごとに数えて読む。文脈行(' ')は旧/新の両方の行数に入る(diff.interHunkContext 等で -U0 でも
            # 出うる)ので、範囲は hunk の見出しではなく実際の '+' 行から作る。"\ No newline" の注記は数えない。
            old_left, new_left = old_count, new_count
            line_no = start
            run_start = None
            while (old_left > 0 or new_left > 0) and i < len(lines):
                body = lines[i]
                i += 1
                kind = body[:1]
                if kind == b"\\":
                    continue
                if kind == b"+":
                    if run_start is None:
                        run_start = line_no
                    line_no += 1
                    new_left -= 1
                    continue
                if run_start is not None and current is not None:
                    ranges[current].append((run_start, line_no - 1))
                run_start = None
                if kind == b"-":
                    old_left -= 1
                elif kind == b" ":
                    old_left -= 1
                    new_left -= 1
                    line_no += 1
                else:
                    raise ToolError(f"差分の hunk の中身が壊れています: {body[:40]!r}")
            if run_start is not None and current is not None:
                ranges[current].append((run_start, line_no - 1))
            if old_left != 0 or new_left != 0:
                raise ToolError("差分の hunk が途中で終わっています")
            continue
    return ranges


def _parse_name_status(data: bytes) -> dict[str, str]:
    """`--name-status -z` → {新パス: 状態文字}。削除は含めない。"""
    fields = data.split(b"\0")
    if fields and fields[-1] == b"":
        fields.pop()
    result: dict[str, str] = {}
    i = 0
    while i < len(fields):
        status = fields[i].decode("ascii")
        letter = status[:1]
        if letter in ("R", "C"):
            new_path = fields[i + 2].decode("utf-8")
            i += 3
        else:
            new_path = fields[i + 1].decode("utf-8")
            i += 2
        if letter != "D":
            result[new_path] = letter
    return result


def _parse_numstat_binary(data: bytes) -> set[str]:
    """`--numstat -z` → git がバイナリとみなした(行数が '-')新パスの集合。"""
    fields = data.split(b"\0")
    binary: set[str] = set()
    i = 0
    while i < len(fields):
        head = fields[i]
        if head == b"":
            i += 1
            continue
        parts = head.split(b"\t")
        if len(parts) == 3 and parts[2] == b"":
            # リネーム/コピー: "<追加>\t<削除>\t" の後に旧パス・新パス
            new_path = fields[i + 2].decode("utf-8")
            i += 3
        else:
            new_path = parts[2].decode("utf-8")
            i += 1
        if parts[0] == b"-":
            binary.add(new_path)
    return binary


# 利用者の git 設定(色・外部 diff・接頭辞・hunk 間の文脈行)に左右されないよう明示する。
_DIFF_FLAGS = ["--no-color", "--no-ext-diff", "--no-textconv", "-M", "--src-prefix=a/", "--dst-prefix=b/",
               "--inter-hunk-context=0"]


def _collect(diff_args: list[str], cwd: str) -> dict[str, FileChange]:
    statuses = _parse_name_status(git(["diff", "--name-status", "-z", *_DIFF_FLAGS, *diff_args], cwd))
    binary = _parse_numstat_binary(git(["diff", "--numstat", "-z", *_DIFF_FLAGS, *diff_args], cwd))
    hunks = parse_unified_diff(git(["diff", "-U0", *_DIFF_FLAGS, *diff_args], cwd))
    changes: dict[str, FileChange] = {}
    for path, status in statuses.items():
        if path in binary:
            ranges = None
        else:
            ranges = tuple(hunks.get(path, ()))
        changes[path] = FileChange(path, status, ranges)
    return changes


def changes_worktree(base: str, cwd: str, include_untracked: bool = True) -> dict[str, FileChange]:
    """`<base>` から作業ツリーまで(stage 済み・未 stage の両方)+ 未追跡の新規ファイル(全行)。"""
    git(["rev-parse", "--verify", "--quiet", base + "^{commit}"], cwd)
    changes = _collect([base, "--"], cwd)
    if include_untracked:
        for raw in git(["ls-files", "--others", "--exclude-standard", "-z"], cwd).split(b"\0"):
            if raw:
                path = raw.decode("utf-8")
                changes[path] = FileChange(path, "?", None)
    return changes


def changes_range(base: str, head: str, cwd: str) -> dict[str, FileChange]:
    """`<base>...<head>`(head と、base との分岐点の差)。CI の PR 用。"""
    for rev in (base, head):
        git(["rev-parse", "--verify", "--quiet", rev + "^{commit}"], cwd)
    return _collect([f"{base}...{head}", "--"], cwd)


def changes_staged(cwd: str) -> dict[str, FileChange]:
    """index と HEAD の差(pre-commit 用)。"""
    return _collect(["--cached", "--"], cwd)


def read_worktree(path: str, cwd: str) -> bytes:
    with open(os.path.join(cwd, path), "rb") as file:
        return file.read()


def read_blob(rev: str, path: str, cwd: str) -> bytes:
    """rev='' なら index(`:path`)、それ以外は `<rev>:path` の中身。"""
    return git(["show", f"{rev}:{path}"], cwd)
