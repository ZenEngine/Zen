#!/usr/bin/env python3
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""Presubmit: AGENTS.md の規約のうち機械で拾えるものを、差分の追加行だけに掛ける。

設計の真実は Docs/Design/Presubmit.md。規則の一覧は同じフォルダの rules.toml(規則ごとに当たる例/当たらない例を持ち、
起動のたびに検証する)。

使い方(リポジトリのどこからでも):
    uv run --script Engine/Tools/Presubmit/presubmit.py                    # HEAD から作業ツリー(+未追跡)
    uv run --script Engine/Tools/Presubmit/presubmit.py --base origin/main  # 基準を変える
    uv run --script Engine/Tools/Presubmit/presubmit.py --base <sha> --head <sha>  # CI(<base>...<head>)
    uv run --script Engine/Tools/Presubmit/presubmit.py --staged           # pre-commit(index の中身を読む)
    uv run --script Engine/Tools/Presubmit/presubmit.py --all Engine/Sources  # ファイル全体の計測(ゲートしない)

終了コード: 0 = 違反なし、1 = 違反あり、2 = ツールエラー(規則表の不正・git の失敗・基準リビジョン不明・検査中の変更)。
"""
from __future__ import annotations

import argparse
import dataclasses
import functools
import os
import re
import sys
import tomllib

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "Python"))
import zen_diff  # noqa: E402
from zen_diff import ToolError  # noqa: E402

RULES_PATH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "rules.toml")
RULES_REPO_PATH = "Engine/Tools/Presubmit/rules.toml"

# ---------------------------------------------------------------------------------------------------------------------
# 字句処理: コメントと文字列リテラルの位置を求め、行番号を保ったまま「見る部分」以外を空白で塗る。
# 完全な構文解析はしない(Docs/Design/Presubmit.md §4.3)。
# ---------------------------------------------------------------------------------------------------------------------

LANGUAGE_BY_EXTENSION = {
    ".h": "c", ".hpp": "c", ".cpp": "c", ".cc": "c", ".cxx": "c", ".inl": "c", ".ixx": "c", ".slang": "c", ".hlsl": "c",
    ".cs": "cs",
    ".ps1": "ps", ".psm1": "ps", ".psd1": "ps",
    ".py": "py", ".toml": "hash", ".yml": "hash", ".yaml": "hash", ".sh": "hash",
    ".bat": "bat", ".cmd": "bat",
    ".json": "json",
}


def language_of(path: str) -> str:
    return LANGUAGE_BY_EXTENSION.get(os.path.splitext(path)[1].lower(), "plain")


def _ident_before(text: str, i: int) -> str:
    j = i
    while j > 0 and (text[j - 1].isalnum() or text[j - 1] == "_"):
        j -= 1
    return text[j:i]


def _scan_quoted(text: str, i: int, quote: str, escape: str | None, multiline: bool) -> int:
    """text[i] が開きの引用符。閉じの次の位置を返す(閉じが無ければ行末かファイル末)。"""
    n = len(text)
    j = i + 1
    while j < n:
        c = text[j]
        if escape is not None and c == escape:
            j += 3 if text.startswith("\r\n", j + 1) else 2  # CRLF の行継続は 3 文字まとめて飛ばす
            continue
        if c == quote:
            return j + 1
        if c == "\n" and not multiline:
            return j
        j += 1
    return n


def _line_end(text: str, i: int) -> int:
    j = text.find("\n", i)
    return len(text) if j < 0 else j


def _spans_c(text: str) -> list[tuple[str, int, int]]:
    spans = []
    n = len(text)
    i = 0
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            j = _line_end(text, i)
            while j < n:  # 行末の \ で次の行もコメントになる
                k = j - 1
                if k > i and text[k] == "\r":
                    k -= 1
                if k <= i or text[k] != "\\":
                    break
                j = _line_end(text, j + 1)
            spans.append(("comment", i, j))
            i = j
        elif c == "/" and nxt == "*":
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            spans.append(("comment", i, j))
            i = j
        elif c == '"':
            prefix = _ident_before(text, i)
            if prefix in ("R", "u8R", "uR", "UR", "LR"):
                open_paren = text.find("(", i + 1)
                delim = text[i + 1:open_paren] if open_paren >= 0 else ""
                close = text.find(")" + delim + '"', open_paren + 1) if open_paren >= 0 else -1
                j = n if close < 0 else close + len(delim) + 2
            else:
                j = _scan_quoted(text, i, '"', "\\", False)
            spans.append(("string", i, j))
            i = j
        elif c == "'":
            prefix = _ident_before(text, i)
            if prefix in ("", "L", "u", "U", "u8"):
                j = _scan_quoted(text, i, "'", "\\", False)
                spans.append(("string", i, j))
                i = j
            else:
                i += 1  # 数値の桁区切り(1'000)
        else:
            i += 1
    return spans


def _spans_cs(text: str) -> list[tuple[str, int, int]]:
    spans = []
    n = len(text)
    i = 0
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            j = _line_end(text, i)
            spans.append(("comment", i, j))
            i = j
        elif c == "/" and nxt == "*":
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            spans.append(("comment", i, j))
            i = j
        elif c == '"':
            quotes = 0
            while i + quotes < n and text[i + quotes] == '"':
                quotes += 1
            if quotes >= 3:  # 生文字列 """...""" (引用符の数で閉じる)
                close = text.find('"' * quotes, i + quotes)
                j = n if close < 0 else close + quotes
            else:
                k = i - 1
                verbatim = False
                while k >= 0 and text[k] in "$@":
                    verbatim = verbatim or text[k] == "@"
                    k -= 1
                if verbatim:
                    j = i + 1
                    while j < n:
                        if text[j] == '"':
                            if j + 1 < n and text[j + 1] == '"':
                                j += 2
                                continue
                            j += 1
                            break
                        j += 1
                else:
                    j = _scan_quoted(text, i, '"', "\\", False)
            spans.append(("string", i, j))
            i = j
        elif c == "'":
            j = _scan_quoted(text, i, "'", "\\", False)
            spans.append(("string", i, j))
            i = j
        else:
            i += 1
    return spans


def _spans_ps(text: str) -> list[tuple[str, int, int]]:
    spans = []
    n = len(text)
    i = 0
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        prev = text[i - 1] if i > 0 else "\n"
        if c == "<" and nxt == "#":
            j = text.find("#>", i + 2)
            j = n if j < 0 else j + 2
            spans.append(("comment", i, j))
            i = j
        elif c == "#" and (prev.isspace() or prev in ";({|"):
            j = _line_end(text, i)
            spans.append(("comment", i, j))
            i = j
        elif c == "@" and nxt in ("'", '"') and text[i + 2:i + 3] in ("\n", "\r"):
            close = re.compile(r"^" + re.escape(nxt) + "@", re.MULTILINE).search(text, i + 2)
            j = n if close is None else close.end()
            spans.append(("string", i, j))
            i = j
        elif c == "'":
            j = i + 1
            while j < n:
                if text[j] == "'":
                    if j + 1 < n and text[j + 1] == "'":
                        j += 2
                        continue
                    j += 1
                    break
                j += 1
            spans.append(("string", i, j))
            i = j
        elif c == '"':
            j = _scan_quoted(text, i, '"', "`", True)
            spans.append(("string", i, j))
            i = j
        else:
            i += 1
    return spans


def _spans_hash(text: str, single_quote_escape: str | None = None) -> list[tuple[str, int, int]]:
    """# コメントの言語。TOML のリテラル文字列・シェルの '...' は \\ でエスケープしない(既定)。Python は両方の引用符で \\ が効く。"""
    spans = []
    n = len(text)
    i = 0
    while i < n:
        c = text[i]
        prev = text[i - 1] if i > 0 else "\n"
        if text.startswith('"""', i) or text.startswith("'''", i):
            close = text.find(text[i:i + 3], i + 3)
            j = n if close < 0 else close + 3
            spans.append(("string", i, j))
            i = j
        elif c in ('"', "'"):
            j = _scan_quoted(text, i, c, "\\" if c == '"' else single_quote_escape, False)
            spans.append(("string", i, j))
            i = j
        elif c == "#" and (prev.isspace() or prev in ";("):
            j = _line_end(text, i)
            spans.append(("comment", i, j))
            i = j
        else:
            i += 1
    return spans


def _spans_bat(text: str) -> list[tuple[str, int, int]]:
    spans = []
    for match in re.finditer(r"^[ \t@]*(?:rem\b|::)[^\n]*", text, re.IGNORECASE | re.MULTILINE):
        spans.append(("comment", match.start(), match.end()))
    commented = [(s, e) for _, s, e in spans]
    for match in re.finditer(r'"[^"\n]*"?', text):
        if not any(s <= match.start() < e for s, e in commented):
            spans.append(("string", match.start(), match.end()))
    return spans


def _spans_json(text: str) -> list[tuple[str, int, int]]:
    spans = []
    i = 0
    n = len(text)
    while i < n:
        if text[i] == '"':
            j = _scan_quoted(text, i, '"', "\\", False)
            spans.append(("string", i, j))
            i = j
        else:
            i += 1
    return spans


_SPANNERS = {"c": _spans_c, "cs": _spans_cs, "ps": _spans_ps, "hash": _spans_hash,
             "py": lambda text: _spans_hash(text, single_quote_escape="\\"), "bat": _spans_bat,
             "json": _spans_json, "plain": lambda text: []}


def _blank(chars: list[str], start: int, end: int) -> None:
    for k in range(start, end):
        if chars[k] not in "\r\n":
            chars[k] = " "


@dataclasses.dataclass
class Views:
    """1 ファイルの見え方。各値は行のリスト(行番号 = 添字 + 1)。"""
    raw: list[str]
    code: list[str]  # コメントと文字列を塗った
    code_strings: list[str]  # コメントだけ塗った
    comments: list[str]  # コメント以外を塗った(plain はコメントの概念が無いので raw と同じ)

    def get(self, name: str) -> list[str]:
        return getattr(self, name)


def make_views(text: str, language: str) -> Views:
    spans = _SPANNERS[language](text)
    code = list(text)
    code_strings = list(text)
    comments = list(text) if language == "plain" else [c if c in "\r\n" else " " for c in text]
    for kind, start, end in spans:
        _blank(code, start, end)
        if kind == "comment":
            _blank(code_strings, start, end)
            comments[start:end] = text[start:end]
    split = lambda chars: "".join(chars).split("\n")  # noqa: E731
    return Views(split(list(text)), split(code), split(code_strings), split(comments))


# ---------------------------------------------------------------------------------------------------------------------
# 規則表
# ---------------------------------------------------------------------------------------------------------------------

@functools.lru_cache(maxsize=None)
def _glob_regex(pattern: str) -> re.Pattern:
    out = []
    i = 0
    while i < len(pattern):
        if pattern.startswith("**/", i):
            out.append("(?:.*/)?")
            i += 3
        elif pattern.startswith("**", i):
            out.append(".*")
            i += 2
        elif pattern[i] == "*":
            out.append("[^/]*")
            i += 1
        elif pattern[i] == "?":
            out.append("[^/]")
            i += 1
        else:
            out.append(re.escape(pattern[i]))
            i += 1
    return re.compile("".join(out) + r"\Z", re.IGNORECASE)  # Windows のリポジトリなので大文字小文字を区別しない


def glob_match(path: str, patterns: list[str]) -> bool:
    return any(_glob_regex(pattern).match(path) for pattern in patterns)


@dataclasses.dataclass
class Sample:
    text: str
    ext: str


@dataclasses.dataclass
class Rule:
    id: str
    message: str
    kind: str  # regex / next_decl / encoding
    extensions: list[str]
    paths: list[str]
    exclude: list[str]
    view: str
    pattern: re.Pattern | None
    unless: re.Pattern | None
    require_next: re.Pattern | None
    hit: list[Sample]
    miss: list[Sample]

    def applies_to(self, path: str) -> bool:
        ext = os.path.splitext(path)[1].lower()
        return ext in self.extensions and glob_match(path, self.paths) and not glob_match(path, self.exclude)


@dataclasses.dataclass
class RuleSet:
    exclude: list[str]
    text_extensions: list[str]
    rules: list[Rule]

    def ids(self) -> set[str]:
        return {rule.id for rule in self.rules}


class ConfigError(ToolError):
    pass


def load_rules(data: bytes, origin: str) -> RuleSet:
    """規則表を読む。TOML としては正しいが型が違う値(text_extensions = [1] 等)も ConfigError(終了コード 2)にする。"""
    try:
        return _load_rules(data, origin)
    except (AttributeError, TypeError, KeyError, ValueError) as error:
        raise ConfigError(f"{origin}: 規則表の値の型が不正です: {error!r}") from error


def _typed(value, expected: type, where: str, name: str):
    if not isinstance(value, expected):
        raise ConfigError(f"{where}: {name} は {expected.__name__} にしてください(実際: {value!r})")
    return value


def _string_list(value, where: str, name: str) -> list[str]:
    _typed(value, list, where, name)
    for item in value:
        _typed(item, str, where, f"{name} の要素")
    return value


def _load_rules(data: bytes, origin: str) -> RuleSet:
    """値の型はここで全部確かめる(検査の途中で例外にしないため。使うときに初めて型が分かる値を残さない)。"""
    try:
        document = tomllib.loads(data.decode("utf-8"))
    except (UnicodeDecodeError, tomllib.TOMLDecodeError) as error:
        raise ConfigError(f"{origin}: 規則表を読めません: {error}") from error
    settings = _typed(document.get("settings", {}), dict, origin, "settings")
    text_extensions = [e.lower() for e in _string_list(settings.get("text_extensions", []), origin, "text_extensions")]
    global_exclude = _string_list(settings.get("exclude", []), origin, "exclude")
    rules = []
    seen = set()
    for entry in _typed(document.get("rule", []), list, origin, "rule"):
        _typed(entry, dict, origin, "rule の要素")
        rule_id = _typed(entry.get("id", ""), str, origin, "id")
        where = f"{origin}: 規則 {rule_id or '(id なし)'}"
        for name in ("kind", "view", "message", "sample_ext", "pattern", "unless", "require_next"):
            if name in entry:
                _typed(entry[name], str, where, name)
        for name in ("paths", "exclude"):
            if name in entry:
                _string_list(entry[name], where, name)
        if entry.get("extensions") != "text":
            _string_list(entry.get("extensions", []), where, "extensions")
        for name in ("hit", "miss"):
            for item in _typed(entry.get(name, []), list, where, name):
                if isinstance(item, dict):
                    _typed(item.get("text"), str, where, f"{name} の text")
                    _typed(item.get("ext", ".x"), str, where, f"{name} の ext")
                else:
                    _typed(item, str, where, f"{name} の要素")
        if not re.fullmatch(r"[a-z0-9]+(?:-[a-z0-9]+)*", rule_id) or rule_id in seen:
            raise ConfigError(f"{where}: id が不正か重複しています")
        seen.add(rule_id)
        kind = entry.get("kind", "regex")
        if kind not in ("regex", "next_decl", "encoding"):
            raise ConfigError(f"{where}: kind が不正です: {kind}")
        extensions = entry.get("extensions", [])
        if extensions == "text":
            extensions = text_extensions
        extensions = [e.lower() for e in extensions]
        if not extensions:
            raise ConfigError(f"{where}: extensions がありません")
        view = entry.get("view", "code")
        if view not in ("raw", "code", "code_strings", "comments"):
            raise ConfigError(f"{where}: view が不正です: {view}")

        def compile_field(name):
            source = entry.get(name)
            if source is None:
                return None
            try:
                return re.compile(source)
            except re.error as error:
                raise ConfigError(f"{where}: {name} の正規表現が不正です: {error}") from error

        default_ext = entry.get("sample_ext", extensions[0])

        def samples(name):
            out = []
            for item in entry.get(name, []):
                if isinstance(item, str):
                    out.append(Sample(item, default_ext))
                else:
                    out.append(Sample(item["text"], item.get("ext", default_ext)))
            return out

        rule = Rule(
            id=rule_id, message=entry.get("message", ""), kind=kind, extensions=extensions,
            paths=entry.get("paths", ["**"]), exclude=entry.get("exclude", []), view=view,
            pattern=compile_field("pattern"), unless=compile_field("unless"), require_next=compile_field("require_next"),
            hit=samples("hit"), miss=samples("miss"))
        if not rule.message:
            raise ConfigError(f"{where}: message がありません")
        if kind in ("regex", "next_decl") and rule.pattern is None:
            raise ConfigError(f"{where}: pattern がありません")
        if kind == "next_decl" and rule.require_next is None:
            raise ConfigError(f"{where}: require_next がありません")
        # 当たる例/当たらない例が無い規則は、わざと壊しても気付けないので受け付けない。
        # encoding はバイト列の検査で TOML に例を書けないため test_presubmit.py が担当する。
        if kind != "encoding" and (not rule.hit or not rule.miss):
            raise ConfigError(f"{where}: hit と miss の例が必要です")
        rules.append(rule)
    return RuleSet(exclude=global_exclude, text_extensions=text_extensions, rules=rules)


# ---------------------------------------------------------------------------------------------------------------------
# 検査
# ---------------------------------------------------------------------------------------------------------------------

ALLOW = re.compile(r"presubmit-allow\(([^)]*)\)\s*:?\s*(.*)")
ALLOW_INVALID_ID = "presubmit-allow-invalid"


@dataclasses.dataclass(frozen=True)
class Violation:
    path: str
    line: int
    rule_id: str
    message: str
    source: str


def _allowances(views: Views) -> dict[int, list[tuple[str, str]]]:
    """行番号 → [(規則 ID, 理由)]。抑止はコメントの中だけ有効。"""
    result: dict[int, list[tuple[str, str]]] = {}
    for index, line in enumerate(views.comments):
        for match in ALLOW.finditer(line):
            reason = re.sub(r"(\*/|#>|-->)\s*$", "", match.group(2)).strip()
            result.setdefault(index + 1, []).append((match.group(1).strip(), reason))
    return result


def _ps_statement(lines: list[str], index: int) -> str:
    """PowerShell のバッククォートによる行継続をつないだ 1 文。"""
    parts = [lines[index]]
    k = index
    while lines[k].rstrip().endswith("`") and k + 1 < len(lines):
        k += 1
        parts.append(lines[k])
    return " ".join(parts)


def _declaration_after_attributes(lines: list[str], index: int, column: int) -> tuple[int, str] | None:
    """lines[index][column] の `[` から始まる属性の並び(複数行にまたがる属性も括弧の対応で読み飛ばす)の後ろにある
    最初の宣言 = (行の添字, その行の残り)。code ビュー(文字列は塗り済み)に対して使うので、文字列中の括弧は数えない。"""
    depth = 0
    k, j = index, column
    while k < len(lines):
        line = lines[k]
        while j < len(line):
            c = line[j]
            if c == "[":
                depth += 1
            elif c == "]":
                depth -= 1
            elif depth == 0 and not c.isspace():
                return k, line[j:].strip()
            j += 1
        k += 1
        j = 0
    return None


def check_text(path: str, text: str, change: zen_diff.FileChange, rule_set: RuleSet, rules: list[Rule]
               ) -> tuple[list[Violation], int]:
    """1 ファイル(UTF-8 として読めたもの)の変更行に規則を当てる。戻り値 = (違反, 使われた抑止の数)。"""
    views = make_views(text, language_of(path))
    allowances = _allowances(views)
    known_ids = rule_set.ids()
    violations: list[Violation] = []
    used_allowances = 0
    changed = [k for k in range(len(views.raw)) if change.contains(k + 1)]

    def suppressed(rule_id: str, line: int) -> bool:
        nonlocal used_allowances
        for at in (line, line - 1):
            for allowed_id, reason in allowances.get(at, []):
                if allowed_id == rule_id and reason:
                    used_allowances += 1
                    return True
        return False

    def report(rule: Rule, index: int):
        if not suppressed(rule.id, index + 1):
            violations.append(Violation(path, index + 1, rule.id, rule.message, views.raw[index].strip()))

    for rule in rules:
        lines = views.get(rule.view)
        if rule.kind == "regex":
            for k in changed:
                if not rule.pattern.search(lines[k]):
                    continue
                if rule.unless is not None and rule.unless.search(_ps_statement(lines, k)):
                    continue
                report(rule, k)
        elif rule.kind == "next_decl":
            changed_set = set(changed)
            for k in range(len(lines)):
                match = rule.pattern.search(lines[k])
                if not match:
                    continue
                declaration = _declaration_after_attributes(lines, k, match.start())
                touched = k in changed_set or (declaration is not None and declaration[0] in changed_set)
                if touched and (declaration is None or not rule.require_next.search(declaration[1])):
                    report(rule, k)

    # 抑止そのものの検査(変更行だけ): 理由なし・存在しない規則 ID は違反。
    for k in changed:
        for allowed_id, reason in allowances.get(k + 1, []):
            if allowed_id not in known_ids or not reason:
                problem = "存在しない規則 ID" if allowed_id not in known_ids else "理由が空"
                violations.append(Violation(path, k + 1, ALLOW_INVALID_ID,
                                            f"presubmit-allow の書式が不正です({problem}: {allowed_id})。"
                                            "`presubmit-allow(<規則ID>): <理由>` と書く", views.raw[k].strip()))
    return violations, used_allowances


def check_encoding(path: str, data: bytes, rule: Rule) -> Violation | None:
    problem = None
    if data.startswith((b"\xff\xfe", b"\xfe\xff")):
        problem = "UTF-16 の BOM があります"
    elif b"\0" in data:
        problem = "NUL バイトを含みます(UTF-16 などで保存された可能性)"
    else:
        try:
            data.decode("utf-8")
        except UnicodeDecodeError as error:
            line = data[:error.start].count(b"\n") + 1
            return Violation(path, line, rule.id, f"{rule.message}(UTF-8 として不正なバイト)", "")
    if problem:
        return Violation(path, 1, rule.id, f"{rule.message}({problem})", "")
    return None


def check_file(path: str, data: bytes, change: zen_diff.FileChange, rule_set: RuleSet) -> tuple[list[Violation], int]:
    rules = [rule for rule in rule_set.rules if rule.applies_to(path)]
    if not rules:
        return [], 0
    violations = []
    encoding_rules = [rule for rule in rules if rule.kind == "encoding"]
    for rule in encoding_rules:
        violation = check_encoding(path, data, rule)
        if violation:
            violations.append(violation)
    try:
        text = data.decode("utf-8-sig")
    except UnicodeDecodeError:
        if not encoding_rules:
            violations.append(Violation(path, 1, "text-utf8", "UTF-8 として読めないため検査できません", ""))
        return violations, 0  # 読めない本文に行の規則は当てない(encoding 規則が報告済み)
    line_rules = [rule for rule in rules if rule.kind != "encoding"]
    if "\0" in text or not line_rules:
        return violations, 0  # 行の規則が掛からないファイル(文書など)は抑止の書式も見ない(書式の説明を書くため)
    line_violations, used = check_text(path, text, change, rule_set, line_rules)
    return violations + line_violations, used


def validate_samples(rule_set: RuleSet) -> list[str]:
    """各規則の hit は当たり、miss は当たらないこと(わざと壊すと落ちることの担保)。"""
    problems = []
    for rule in rule_set.rules:
        if rule.kind == "encoding":
            continue
        for expect_hit, samples in ((True, rule.hit), (False, rule.miss)):
            for sample in samples:
                change = zen_diff.FileChange("sample" + sample.ext, "?", None)
                found, _ = check_text("sample" + sample.ext, sample.text, change, rule_set, [rule])
                hit = any(v.rule_id == rule.id for v in found)
                if hit != expect_hit:
                    label = "hit なのに当たらない" if expect_hit else "miss なのに当たる"
                    problems.append(f"規則 {rule.id}: {label}: {sample.text!r}")
    return problems


# ---------------------------------------------------------------------------------------------------------------------
# 対象の収集(差分と本文を同じ状態から取る。Docs/Design/Presubmit.md §4.2)
# ---------------------------------------------------------------------------------------------------------------------

def _filter_excluded(changes: dict[str, zen_diff.FileChange], rule_set: RuleSet) -> dict[str, zen_diff.FileChange]:
    return {path: change for path, change in changes.items() if not glob_match(path, rule_set.exclude)}


def collect_worktree(base: str, root: str, rule_set: RuleSet):
    """差分 → 本文 → 差分 → 本文 の順に取り、両方が一致したときだけ使う(並行セッションの書き換え対策)。"""
    for _ in range(2):
        first = _filter_excluded(zen_diff.changes_worktree(base, root), rule_set)
        contents_first = _read_all(first, root)
        second = _filter_excluded(zen_diff.changes_worktree(base, root), rule_set)
        contents_second = _read_all(second, root)
        if first == second and contents_first == contents_second:
            return second, contents_second
    raise ToolError("検査中にファイルが書き換わり続けています(並行する作業が終わってから再実行してください)")


def _read_all(changes, root):
    contents = {}
    for path in changes:
        try:
            contents[path] = zen_diff.read_worktree(path, root)
        except OSError:
            contents[path] = None  # 取得の間に消えた → 呼び出し側の比較で不一致になり取り直す
    return contents


def collect_blobs(changes, rev: str, root: str):
    return changes, {path: zen_diff.read_blob(rev, path, root) for path in changes}


def collect_all(paths: list[str], root: str, rule_set: RuleSet):
    listed = zen_diff.git(["ls-files", "-z", "--", *paths], root).split(b"\0")
    changes = {}
    for raw in listed:
        if raw:
            path = raw.decode("utf-8")
            changes[path] = zen_diff.FileChange(path, "A", None)
    changes = _filter_excluded(changes, rule_set)
    return changes, _read_all(changes, root)


# ---------------------------------------------------------------------------------------------------------------------
# 入口
# ---------------------------------------------------------------------------------------------------------------------

def run(argv=None) -> int:
    parser = argparse.ArgumentParser(description="規約の機械チェック(差分の追加行だけ)。Docs/Design/Presubmit.md")
    parser.add_argument("--base", default=None, help="差分の基準(既定 HEAD。--head と併用すると <base>...<head>)")
    parser.add_argument("--head", default=None, help="差分の先端(CI 用)。本文と規則表もこのリビジョンから読む")
    parser.add_argument("--staged", action="store_true", help="index の差分と中身(pre-commit 用)")
    parser.add_argument("--all", nargs="+", metavar="PATH", help="指定パス以下の追跡ファイル全体(計測用。終了コードは常に 0)")
    parser.add_argument("--repo", default=None, help="リポジトリのルート(既定: 現在のディレクトリから git で引く)")
    args = parser.parse_args(argv)

    try:
        root = args.repo or zen_diff.repo_root(os.getcwd())
        modes = sum(1 for flag in (args.staged, args.all is not None, args.head is not None) if flag)
        if modes > 1:
            raise ToolError("--staged / --all / --head は同時に使えません")
        if args.head is not None and args.base is None:
            raise ToolError("--head には --base が必要です")

        # 規則表: CI(--head)は検査対象のリビジョンのものを使う。それ以外は作業ツリーのもの。
        if args.head is not None:
            rule_set = load_rules(zen_diff.read_blob(args.head, RULES_REPO_PATH, root), f"{args.head}:{RULES_REPO_PATH}")
        else:
            with open(RULES_PATH, "rb") as file:
                rule_set = load_rules(file.read(), RULES_PATH)
        problems = validate_samples(rule_set)
        if problems:
            raise ConfigError("規則表の例が規則と合いません:\n  " + "\n  ".join(problems))

        if args.all is not None:
            changes, contents = collect_all(args.all, root, rule_set)
        elif args.staged:
            changes, contents = collect_blobs(_filter_excluded(zen_diff.changes_staged(root), rule_set), "", root)
        elif args.head is not None:
            changes, contents = collect_blobs(
                _filter_excluded(zen_diff.changes_range(args.base, args.head, root), rule_set), args.head, root)
        else:
            changes, contents = collect_worktree(args.base or "HEAD", root, rule_set)
    except ToolError as error:
        print(f"[presubmit] ツールエラー: {error}", file=sys.stderr)
        return 2

    violations: list[Violation] = []
    used_allowances = 0
    for path in sorted(changes):
        data = contents[path]
        if data is None:
            print(f"[presubmit] ツールエラー: {path} を読めません", file=sys.stderr)
            return 2
        found, used = check_file(path, data, changes[path], rule_set)
        violations += found
        used_allowances += used

    # presubmit-allow(no-custom-env-var): GitHub Actions が立てる変数(注釈の出力形式の切り替え。挙動は変えない)
    in_actions = os.environ.get("GITHUB_ACTIONS") == "true"
    for v in violations:
        untracked = "(未追跡)" if changes[v.path].status == "?" else ""
        print(f"{v.path}:{v.line}: [{v.rule_id}] {v.message}{untracked}")
        if v.source:
            print(f"    {v.source}")
        if in_actions:
            print(f"::error file={v.path},line={v.line},title={v.rule_id}::{v.message}")

    print(f"[presubmit] 対象 {len(changes)} ファイル / 違反 {len(violations)} 件 / 使われた抑止 {used_allowances} 件")
    if args.all is not None:
        counts: dict[str, int] = {}
        for v in violations:
            counts[v.rule_id] = counts.get(v.rule_id, 0) + 1
        for rule_id, count in sorted(counts.items(), key=lambda item: -item[1]):
            print(f"  {rule_id}: {count}")
        return 0
    return 1 if violations else 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    sys.exit(run())
