# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""zen_diff の単体テスト。一時ディレクトリに git リポジトリを作って実際の git の出力で確かめる。"""
import os
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import zen_diff  # noqa: E402


def run_git(cwd, *args):
    subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", *args],
                   cwd=cwd, check=True, capture_output=True)


def write(cwd, path, data):
    full = os.path.join(cwd, path)
    os.makedirs(os.path.dirname(full) or cwd, exist_ok=True)
    with open(full, "wb") as file:
        file.write(data if isinstance(data, bytes) else data.encode("utf-8"))


class UnquoteTest(unittest.TestCase):
    def test_plain_path_is_unchanged(self):
        self.assertEqual(zen_diff.unquote_git_path("b/a b.cpp"), "b/a b.cpp")

    def test_octal_utf8_and_escapes(self):
        self.assertEqual(zen_diff.unquote_git_path('"b/\\346\\227\\245.cpp"'), "b/日.cpp")
        self.assertEqual(zen_diff.unquote_git_path('"b/q\\"t\\\\x\\tz"'), 'b/q"t\\x\tz')

    def test_broken_escape_is_error(self):
        with self.assertRaises(zen_diff.ToolError):
            zen_diff.unquote_git_path('"b/\\q"')


class ParseDiffTest(unittest.TestCase):
    def test_added_line_that_looks_like_header_is_not_a_header(self):
        diff = (b"diff --git a/x.cpp b/x.cpp\n--- a/x.cpp\n+++ b/x.cpp\n"
                b"@@ -1,0 +2,2 @@\n+++ not a header\n+second\n"
                b"@@ -5 +7 @@\n-old\n+new\n")
        self.assertEqual(zen_diff.parse_unified_diff(diff), {"x.cpp": [(2, 3), (7, 7)]})

    def test_context_lines_do_not_widen_range_or_swallow_next_file(self):
        diff = (b"diff --git a/x.cpp b/x.cpp\n--- a/x.cpp\n+++ b/x.cpp\n"
                b"@@ -2,3 +2,3 @@\n-a\n+A\n b\n-c\n+C\n"
                b"diff --git a/y.cpp b/y.cpp\n--- a/y.cpp\n+++ b/y.cpp\n@@ -1 +1 @@\n-y\n+Y\n")
        self.assertEqual(zen_diff.parse_unified_diff(diff), {"x.cpp": [(2, 2), (4, 4)], "y.cpp": [(1, 1)]})

    def test_truncated_hunk_is_error(self):
        diff = b"diff --git a/x.cpp b/x.cpp\n--- a/x.cpp\n+++ b/x.cpp\n@@ -1,0 +1,2 @@\n+a\n"
        with self.assertRaises(zen_diff.ToolError):
            zen_diff.parse_unified_diff(diff)

    def test_delete_only_hunk_has_no_range(self):
        diff = b"diff --git a/x.cpp b/x.cpp\n--- a/x.cpp\n+++ b/x.cpp\n@@ -3,2 +2,0 @@\n-a\n-b\n"
        self.assertEqual(zen_diff.parse_unified_diff(diff), {"x.cpp": []})


class GitIntegrationTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.repo = self._tmp.name
        run_git(self.repo, "init", "-q")
        # 既定(quotePath=true)でも zen_diff が -c で上書きして日本語パスを取れることを確かめる。
        run_git(self.repo, "config", "core.quotePath", "true")
        write(self.repo, "src/日本 語.cpp", "a\nb\nc\n")
        write(self.repo, "src/keep.cpp", "1\n2\n3\n4\n")
        write(self.repo, "src/old_name.cpp", "x\ny\nz\nw\n")
        write(self.repo, "src/gone.cpp", "bye\n")
        run_git(self.repo, "add", "-A")
        run_git(self.repo, "commit", "-q", "-m", "base")

    def tearDown(self):
        self._tmp.cleanup()

    def test_worktree_changes(self):
        write(self.repo, "src/日本 語.cpp", "a\nB\nc\n++ x\n")
        write(self.repo, "src/keep.cpp", "1\n4\n")  # 削除だけ
        os.replace(os.path.join(self.repo, "src/old_name.cpp"), os.path.join(self.repo, "src/new_name.cpp"))
        write(self.repo, "src/new_name.cpp", "x\ny\nz\nw\nadded\n")
        run_git(self.repo, "add", "-A", "src/new_name.cpp", "src/old_name.cpp")
        os.remove(os.path.join(self.repo, "src/gone.cpp"))
        write(self.repo, "src/未追跡.h", "new\n")
        write(self.repo, "src/utf16.cpp", "int x;\n".encode("utf-16"))
        run_git(self.repo, "add", "src/utf16.cpp")

        changes = zen_diff.changes_worktree("HEAD", self.repo)

        self.assertEqual(changes["src/日本 語.cpp"].ranges, ((2, 2), (4, 4)))
        self.assertEqual(changes["src/keep.cpp"].ranges, ())
        self.assertEqual(changes["src/new_name.cpp"].status, "R")
        self.assertEqual(changes["src/new_name.cpp"].ranges, ((5, 5),))
        self.assertNotIn("src/old_name.cpp", changes)
        self.assertNotIn("src/gone.cpp", changes)
        self.assertEqual(changes["src/未追跡.h"], zen_diff.FileChange("src/未追跡.h", "?", None))
        self.assertIsNone(changes["src/utf16.cpp"].ranges)  # git がバイナリとみなす → ファイル全体

    def test_inter_hunk_context_setting_is_overridden(self):
        run_git(self.repo, "config", "diff.interHunkContext", "10")
        write(self.repo, "src/keep.cpp", "ONE\n2\n3\nFOUR\n")
        write(self.repo, "src/old_name.cpp", "x\ny\nz\nW\n")
        changes = zen_diff.changes_worktree("HEAD", self.repo)
        self.assertEqual(changes["src/keep.cpp"].ranges, ((1, 1), (4, 4)))
        self.assertEqual(changes["src/old_name.cpp"].ranges, ((4, 4),))

    def test_staged_and_blob_reads_index_not_worktree(self):
        write(self.repo, "src/keep.cpp", "1\n2\n3\n4\nstaged\n")
        run_git(self.repo, "add", "src/keep.cpp")
        write(self.repo, "src/keep.cpp", "1\n2\n3\n4\nworktree\n")
        changes = zen_diff.changes_staged(self.repo)
        self.assertEqual(changes["src/keep.cpp"].ranges, ((5, 5),))
        self.assertEqual(zen_diff.read_blob("", "src/keep.cpp", self.repo), b"1\n2\n3\n4\nstaged\n")

    def test_range_between_commits(self):
        write(self.repo, "src/keep.cpp", "1\n2\nnew\n3\n4\n")
        run_git(self.repo, "commit", "-q", "-am", "next")
        changes = zen_diff.changes_range("HEAD~1", "HEAD", self.repo)
        self.assertEqual(changes["src/keep.cpp"].ranges, ((3, 3),))

    def test_unknown_base_is_tool_error(self):
        with self.assertRaises(zen_diff.ToolError):
            zen_diff.changes_worktree("no-such-revision", self.repo)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    unittest.main()
