# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""presubmit の自己テスト(字句処理・抑止・文字コード・規則表の検証・差分モード)。

規則ごとの「当たる例/当たらない例」は rules.toml 側にあり、presubmit が起動のたびに検証する(ここでは
その検証が壊れた規則を本当に検出できるかを確かめる)。
"""
import contextlib
import io
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import presubmit  # noqa: E402
import zen_diff  # noqa: E402  (presubmit が sys.path に足している)


def views(text, language):
    return presubmit.make_views(text, language)


class LexerTest(unittest.TestCase):
    def test_line_count_is_preserved(self):
        text = "a /* x\ny */ b\n\"s\" // c\n"
        v = views(text, "c")
        self.assertEqual(len(v.raw), len(v.code))
        self.assertEqual(len(v.raw), len(v.comments))

    def test_c_comments_and_strings(self):
        v = views('int a; // int\nauto s = "int"; /* int */ long b;\n', "c")
        self.assertEqual(v.code[0].strip(), "int a;")
        self.assertNotIn("int", v.code[1])
        self.assertIn("long b;", v.code[1])
        self.assertIn('"int"', v.code_strings[1])
        self.assertIn("/* int */", v.comments[1])

    def test_c_raw_string_and_char_and_digit_separator(self):
        v = views('auto r = R"x(int " )x"; char c = \'"\'; auto n = 1\'000; int z;\n', "c")
        self.assertNotIn("int \"", v.code[0])
        self.assertIn("int z;", v.code[0])  # 桁区切りの ' を文字リテラルと取り違えていない

    def test_c_line_comment_continuation(self):
        v = views("// a \\\nint hidden;\nint shown;\n", "c")
        self.assertNotIn("int", v.code[1])
        self.assertIn("int shown;", v.code[2])

    def test_cs_verbatim_raw_and_interpolated(self):
        text = 'var a = @"C:\\x"" // no";\nvar b = """\n  // raw\n  """;\nvar c = $"{x}"; // real\n'
        v = views(text, "cs")
        self.assertIn("var a =", v.code[0])
        self.assertNotIn("//", v.comments[0])  # 逐語的文字列の中の // はコメントではない
        self.assertNotIn("raw", v.comments[2])
        self.assertIn("// real", v.comments[4])

    def test_ps_comments_strings_and_here_string(self):
        text = "$a = 'x # y' # real\n$b = @\"\n# not comment\n\"@\n$c#d = 1\n"
        v = views(text, "ps")
        self.assertIn("# real", v.comments[0])
        self.assertNotIn("# y", v.comments[0])
        self.assertNotIn("#", v.comments[2])
        self.assertEqual(v.comments[4].strip(), "")  # 語の途中の # はコメントではない

    def test_c_string_continuation_with_crlf(self):
        v = views('auto s = "hello \\\r\nworld"; int x;\r\n', "c")
        self.assertIn("int x;", v.code[1])  # 文字列の後ろのコードを文字列として塗っていない

    def test_python_escaped_single_quote(self):
        v = views("s = 'it\\'s #'; tool = 'C:/SDK/tool.exe'\n", "py")
        self.assertEqual(v.comments[0].strip(), "")  # 文字列中の # をコメントと取り違えていない
        self.assertIn("tool =", v.code[0])

    def test_hash_language_triple_quote(self):
        v = views('x = 1  # c\ns = """\n# not\n"""\n', "hash")
        self.assertIn("# c", v.comments[0])
        self.assertNotIn("#", v.comments[2])


def rule_set():
    with open(presubmit.RULES_PATH, "rb") as file:
        return presubmit.load_rules(file.read(), presubmit.RULES_PATH)


def check(path, text, rules=None):
    rs = rule_set()
    change = zen_diff.FileChange(path, "?", None)
    found, used = presubmit.check_file(path, text.encode("utf-8"), change, rs)
    return [v.rule_id for v in found], used


class SuppressionTest(unittest.TestCase):
    def test_reasoned_allow_on_same_or_previous_line(self):
        found, used = check("Engine/Sources/Core/Private/X.cpp",
                            "int a; // presubmit-allow(cpp-no-plain-int): 外部 API の署名\n"
                            "// presubmit-allow(cpp-no-plain-int): 外部 API の署名\nint b;\n")
        self.assertEqual(found, [])
        self.assertEqual(used, 2)

    def test_allow_without_reason_is_a_violation(self):
        found, _ = check("Engine/Sources/Core/Private/X.cpp", "int a; // presubmit-allow(cpp-no-plain-int):\n")
        self.assertIn("cpp-no-plain-int", found)
        self.assertIn(presubmit.ALLOW_INVALID_ID, found)

    def test_allow_with_unknown_rule_is_a_violation(self):
        found, _ = check("Engine/Sources/Core/Private/X.cpp", "int32_t a; // presubmit-allow(no-such-rule): 理由\n")
        self.assertEqual(found, [presubmit.ALLOW_INVALID_ID])

    def test_documents_may_describe_the_allow_syntax(self):
        found, _ = check("Docs/Design/X.md", "`presubmit-allow(...)` と書く\n")
        self.assertEqual(found, [])

    def test_allow_inside_string_does_not_count(self):
        found, _ = check("Engine/Sources/Core/Private/X.cpp",
                         'int a = f(u8"presubmit-allow(cpp-no-plain-int): x");\n')
        self.assertIn("cpp-no-plain-int", found)


class EncodingTest(unittest.TestCase):
    def _check_bytes(self, path, data):
        change = zen_diff.FileChange(path, "?", None)
        found, _ = presubmit.check_file(path, data, change, rule_set())
        return found

    def test_utf16_source_is_reported_not_skipped(self):
        found = self._check_bytes("Engine/Sources/Core/Private/X.cpp", "int32_t a;\n".encode("utf-16"))
        self.assertEqual([v.rule_id for v in found], ["text-utf8"])

    def test_nul_without_bom_is_reported(self):
        found = self._check_bytes("Verify.ps1", b"a\0b\n")
        self.assertEqual([v.rule_id for v in found], ["text-utf8"])

    def test_cp932_reports_line(self):
        found = self._check_bytes("Docs/Design/X.md", "ok\n".encode() + "日本語\n".encode("cp932"))
        self.assertEqual([(v.rule_id, v.line) for v in found], [("text-utf8", 2)])

    def test_utf8_with_bom_is_fine(self):
        self.assertEqual(self._check_bytes("Engine/Sources/Editor/X.cs", b"\xef\xbb\xbfclass X {}\n"), [])

    def test_unknown_binary_extension_is_ignored(self):
        self.assertEqual(self._check_bytes("Engine/Content/X.znasset", b"\0\1\2"), [])


class RuleTableTest(unittest.TestCase):
    def _load(self, body):
        return presubmit.load_rules(("[settings]\ntext_extensions = ['.cpp']\n" + body).encode("utf-8"), "test")

    def test_real_rules_samples_pass(self):
        self.assertEqual(presubmit.validate_samples(rule_set()), [])

    def test_broken_pattern_is_detected_by_samples(self):
        # わざと壊した規則(int を拾わない)を、例の検証が検出できること。
        rs = self._load("[[rule]]\nid = 'x'\nmessage = 'm'\nextensions = ['.cpp']\npattern = 'long'\n"
                        "hit = ['int a;']\nmiss = ['int32_t a;']\n")
        self.assertEqual(len(presubmit.validate_samples(rs)), 1)

    def test_rule_without_samples_is_rejected(self):
        with self.assertRaises(presubmit.ConfigError):
            self._load("[[rule]]\nid = 'x'\nmessage = 'm'\nextensions = ['.cpp']\npattern = 'a'\nhit = ['a']\n")

    def test_wrong_value_type_is_config_error(self):
        with self.assertRaises(presubmit.ConfigError):
            presubmit.load_rules(b"[settings]\ntext_extensions = [1]\n", "test")
        with self.assertRaises(presubmit.ConfigError):
            self._load("[[rule]]\nid = 'x'\nmessage = 'm'\nextensions = ['.cpp']\npattern = 1\nhit = ['a']\nmiss = ['b']\n")

    def test_duplicate_id_is_rejected(self):
        rule = "[[rule]]\nid = 'x'\nmessage = 'm'\nextensions = ['.cpp']\npattern = 'a'\nhit = ['a']\nmiss = ['b']\n"
        with self.assertRaises(presubmit.ConfigError):
            self._load(rule + rule)


def git(cwd, *args):
    return subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", *args],
                          cwd=cwd, check=True, capture_output=True)


def write(root, path, text):
    full = os.path.join(root, path)
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "w", encoding="utf-8", newline="\n") as file:
        file.write(text)


class ModeTest(unittest.TestCase):
    """一時リポジトリで差分モードごとの対象・本文の取得元・終了コードを確かめる。"""

    SOURCE = "Engine/Sources/Core/Private/X.cpp"

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.repo = self._tmp.name
        git(self.repo, "init", "-q")
        os.makedirs(os.path.join(self.repo, "Engine/Tools/Presubmit"))
        shutil.copy(presubmit.RULES_PATH, os.path.join(self.repo, presubmit.RULES_REPO_PATH))
        write(self.repo, self.SOURCE, "int legacy; // 既存の負債\nint32_t ok;\n")
        git(self.repo, "add", "-A")
        git(self.repo, "commit", "-q", "-m", "base")

    def tearDown(self):
        self._tmp.cleanup()

    def run_presubmit(self, *args):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            code = presubmit.run(["--repo", self.repo, *args])
        return code, out.getvalue()

    def test_clean_change_passes_despite_existing_debt(self):
        write(self.repo, self.SOURCE, "int legacy; // 既存の負債\nint32_t ok;\nint64_t added;\n")
        self.assertEqual(self.run_presubmit()[0], 0)

    def test_violation_on_added_line_fails(self):
        write(self.repo, self.SOURCE, "int legacy; // 既存の負債\nint32_t ok;\nint added;\n")
        code, out = self.run_presubmit()
        self.assertEqual(code, 1)
        self.assertIn(f"{self.SOURCE}:3: [cpp-no-plain-int]", out)
        self.assertNotIn(f"{self.SOURCE}:1:", out)

    def test_untracked_new_file_is_checked(self):
        write(self.repo, "Engine/Sources/Core/Private/新規 ファイル.cpp", "std::function<void()> f;\n")
        code, out = self.run_presubmit()
        self.assertEqual(code, 1)
        self.assertIn("[cpp-no-std-function]", out)
        self.assertIn("(未追跡)", out)

    def test_staged_reads_index_not_worktree(self):
        write(self.repo, self.SOURCE, "int legacy; // 既存の負債\nint32_t ok;\nint staged;\n")
        git(self.repo, "add", self.SOURCE)
        write(self.repo, self.SOURCE, "int legacy; // 既存の負債\nint32_t ok;\nint32_t staged;\n")
        self.assertEqual(self.run_presubmit("--staged")[0], 1)
        self.assertEqual(self.run_presubmit()[0], 0)  # 作業ツリーは直っている

    def test_head_mode_reads_head_blob(self):
        write(self.repo, self.SOURCE, "int legacy; // 既存の負債\nint32_t ok;\nint committed;\n")
        git(self.repo, "commit", "-q", "-am", "next")
        write(self.repo, self.SOURCE, "fixed only in worktree\n")
        code, out = self.run_presubmit("--base", "HEAD~1", "--head", "HEAD")
        self.assertEqual(code, 1)
        self.assertIn(f"{self.SOURCE}:3: [cpp-no-plain-int]", out)

    def test_unknown_base_is_tool_error(self):
        self.assertEqual(self.run_presubmit("--base", "no-such-rev")[0], 2)

    def test_broken_rules_at_head_is_tool_error_end_to_end(self):
        # 読み込み時に型を確かめないと、検査の途中(paths の照合)で未処理例外 = 終了コード 1 になる。
        path = os.path.join(self.repo, presubmit.RULES_REPO_PATH)
        with open(path, encoding="utf-8") as file:
            text = file.read()
        original = 'paths = ["Engine/Sources/**", "Engine/Plugins/**", "Engine/Tools/**", "Samples/**"]'
        self.assertIn(original, text)
        text = text.replace(original, "paths = [1]", 1)  # TOML としては正しい(キーの重複などで別の理由で落ちないこと)
        with open(path, "w", encoding="utf-8", newline="\n") as file:
            file.write(text)
        write(self.repo, self.SOURCE, "int legacy; // 既存の負債\nint32_t ok;\nint added;\n")
        git(self.repo, "commit", "-q", "-am", "broken rules")
        code, out = self.run_presubmit("--base", "HEAD~1", "--head", "HEAD")
        self.assertEqual(code, 2)
        self.assertIn("paths の要素", out)

    def test_head_without_base_is_tool_error(self):
        self.assertEqual(self.run_presubmit("--head", "HEAD")[0], 2)

    def test_github_annotation(self):
        write(self.repo, self.SOURCE, "int legacy; // 既存の負債\nint32_t ok;\nint added;\n")
        previous = os.environ.get("GITHUB_ACTIONS")
        os.environ["GITHUB_ACTIONS"] = "true"
        try:
            _, out = self.run_presubmit()
        finally:
            if previous is None:
                del os.environ["GITHUB_ACTIONS"]
            else:
                os.environ["GITHUB_ACTIONS"] = previous
        self.assertIn(f"::error file={self.SOURCE},line=3,title=cpp-no-plain-int::", out)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    unittest.main()
