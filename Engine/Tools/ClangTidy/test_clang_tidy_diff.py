# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""clang_tidy_diff の判定と終了コードのテスト。clang-tidy は偽物(runner の差し替え)で、git は一時リポジトリで回す。"""
import contextlib
import io
import os
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import clang_tidy_diff  # noqa: E402

WARNING = "x.cpp:2:5: warning: use of foo [bugprone-foo]\n1 warning generated.\n"


def fake_runner(returncode, stdout="", stderr=""):
    def run(command, **kwargs):
        return subprocess.CompletedProcess(command, returncode, stdout, stderr)
    return run


class ClassifyTest(unittest.TestCase):
    def test_clean(self):
        self.assertEqual(clang_tidy_diff.classify(0, ""), clang_tidy_diff.CLEAN)

    def test_findings(self):
        self.assertEqual(clang_tidy_diff.classify(0, WARNING), clang_tidy_diff.FINDINGS)

    def test_nonzero_without_output_is_failure(self):
        self.assertEqual(clang_tidy_diff.classify(3, ""), clang_tidy_diff.FAILURE)

    def test_nonzero_after_findings_is_failure(self):
        self.assertEqual(clang_tidy_diff.classify(-1073741819, WARNING), clang_tidy_diff.FAILURE)

    def test_compile_error_is_failure(self):
        output = "x.cpp:1:10: error: 'foo.h' file not found [clang-diagnostic-error]\n"
        self.assertEqual(clang_tidy_diff.classify(0, output), clang_tidy_diff.FAILURE)


class MainTest(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.repo = self._tmp.name
        self._git("init", "-q")
        self._write("x.cpp", "int32_t a;\n")
        self._git("add", "-A")
        self._git("commit", "-q", "-m", "base")
        self._write("x.cpp", "int32_t a;\nint32_t b;\n")
        self._git("commit", "-q", "-am", "change")
        self._cwd = os.getcwd()
        os.chdir(self.repo)

    def tearDown(self):
        os.chdir(self._cwd)
        self._tmp.cleanup()

    def _git(self, *args):
        subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", *args],
                       cwd=self.repo, check=True, capture_output=True)

    def _write(self, path, text):
        with open(os.path.join(self.repo, path), "w", encoding="utf-8", newline="\n") as file:
            file.write(text)

    def _main(self, runner, *extra):
        argv = ["--base", "HEAD~1", "--clang-tidy", "fake", "--build-path", ".", *extra]
        with contextlib.redirect_stdout(io.StringIO()):
            return clang_tidy_diff.main(argv, runner=runner)

    def test_clean_is_zero(self):
        self.assertEqual(self._main(fake_runner(0)), 0)

    def test_findings_gate(self):
        self.assertEqual(self._main(fake_runner(0, WARNING)), 1)
        self.assertEqual(self._main(fake_runner(0, WARNING), "--report-only"), 0)

    def test_silent_crash_fails_even_in_report_only(self):
        self.assertEqual(self._main(fake_runner(5)), 2)
        self.assertEqual(self._main(fake_runner(5), "--report-only"), 2)

    def test_crash_after_findings_fails_even_in_report_only(self):
        self.assertEqual(self._main(fake_runner(-1073741819, WARNING), "--report-only"), 2)

    def test_unknown_base_fails(self):
        argv = ["--base", "no-such-rev", "--clang-tidy", "fake", "--build-path", "."]
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(clang_tidy_diff.main(argv, runner=fake_runner(0)), 2)

    def test_worktree_differing_from_head_fails(self):
        self._write("x.cpp", "int32_t a;\nint32_t fixed_only_in_worktree;\n")
        self.assertEqual(self._main(fake_runner(0)), 2)

    def test_head_other_than_checkout_fails(self):
        argv = ["--base", "HEAD~1", "--head", "HEAD~1", "--clang-tidy", "fake", "--build-path", "."]
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(clang_tidy_diff.main(argv, runner=fake_runner(0)), 2)

    def test_untracked_header_fails(self):
        self._write("Config.h", "#define HIDE_PROBLEMS 1\n")
        self.assertEqual(self._main(fake_runner(0)), 2)

    def test_ignored_header_is_allowed(self):
        self._write(".gitignore", "Thirdparty/\n")
        self._git("add", ".gitignore")
        self._git("commit", "-q", "-m", "ignore")
        os.makedirs(os.path.join(self.repo, "Thirdparty"))
        self._write("Thirdparty/dep.h", "// placed by Setup\n")
        self.assertEqual(self._main(fake_runner(0)), 0)

    def test_non_cpp_worktree_change_is_ignored(self):
        self._write("tool.exe", "rebuilt by Setup")
        self._git("add", "tool.exe")
        self.assertEqual(self._main(fake_runner(0)), 0)

    def test_line_filter_is_the_changed_line(self):
        seen = []

        def run(command, **kwargs):
            seen.append(command)
            return subprocess.CompletedProcess(command, 0, "", "")
        self._main(run)
        line_filter = next(arg for arg in seen[0] if arg.startswith("-line-filter="))
        self.assertIn('"lines": [[2, 2]]', line_filter)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8")
    unittest.main()
