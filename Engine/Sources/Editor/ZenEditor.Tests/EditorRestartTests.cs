using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Linq;
using Xunit;
using ZenEditor.App;

namespace ZenEditor.Tests
{
    /// <summary>
    /// エディタ自身の再起動(--waitForPid)。新プロセスは古い方の終了を待ってから起動を続ける
    /// —— 待たないと、古い方が終了時に書き戻す設定で変更が消え、窓も 2 枚見える。
    /// </summary>
    public class EditorRestartTests
    {
        [Fact]
        public void BuildArguments_KeepsTheOriginalArguments_AndAppendsTheSwitch()
        {
            IReadOnlyList<string> arguments = EditorRestart.BuildArguments(
                new[] { "--project", @"E:\Zen\Samples\Sandbox\Sandbox.znproj", "--allow-eval" }, pid: 1234);

            Assert.Equal(
                new[] { "--project", @"E:\Zen\Samples\Sandbox\Sandbox.znproj", "--allow-eval", "--waitForPid=1234" },
                arguments);
        }

        [Fact]
        public void BuildArguments_DoesNotStackTheSwitch_AcrossRepeatedRestarts()
        {
            // 再起動を重ねるたびに --waitForPid が増えると、いつか古い pid を待って止まる。
            IReadOnlyList<string> once = EditorRestart.BuildArguments(new[] { "--allow-eval" }, pid: 10);
            IReadOnlyList<string> twice = EditorRestart.BuildArguments(once, pid: 20);
            IReadOnlyList<string> thrice = EditorRestart.BuildArguments(twice, pid: 30);

            Assert.Single(thrice, a => a.StartsWith("--waitForPid", StringComparison.Ordinal));
            Assert.Equal(new[] { "--allow-eval", "--waitForPid=30" }, thrice);
        }

        [Fact]
        public void BuildArguments_AlsoDropsTheValueOfTheSeparatedForm()
        {
            // "--waitForPid" "123" の形。スイッチだけ落として値を残すと、裸の "123" が引数に紛れる。
            IReadOnlyList<string> arguments = EditorRestart.BuildArguments(
                new[] { "--waitForPid", "123", "--allow-eval" }, pid: 7);

            Assert.Equal(new[] { "--allow-eval", "--waitForPid=7" }, arguments);
        }

        [Theory]
        [InlineData(new[] { "--waitForPid=42" }, 42)]
        [InlineData(new[] { "--waitForPid", "42" }, 42)]
        [InlineData(new[] { "--project", "x", "--waitForPid=42", "--allow-eval" }, 42)]
        public void ParseWaitForPid_ReadsBothForms(string[] arguments, int expected) =>
            Assert.Equal(expected, EditorRestart.ParseWaitForPid(arguments));

        // 単一の string[] 引数なので (object) へ明示キャストする(params object[] へ配列をそのまま渡す形)。
        [Theory]
        [InlineData((object)new string[] { })]
        [InlineData((object)new string[] { "--allow-eval" })]
        [InlineData((object)new string[] { "--waitForPid" })]     // 値が無い
        [InlineData((object)new string[] { "--waitForPid=" })]    // 空
        [InlineData((object)new string[] { "--waitForPid=abc" })] // 数値でない
        [InlineData((object)new string[] { "--waitForPid=0" })]   // pid 0 は待つ相手にならない
        [InlineData((object)new string[] { "--waitForPid=-1" })]
        public void ParseWaitForPid_ReturnsNullWhenAbsentOrBroken(string[] arguments)
        {
            // 壊れた引数で起動を止めない(待たずに進む)。
            Assert.Null(EditorRestart.ParseWaitForPid(arguments));
        }

        [Fact]
        public void WaitForExit_ReturnsImmediately_ForSelfOrUnknownProcesses()
        {
            Assert.True(EditorRestart.WaitForExit(Environment.ProcessId, TimeSpan.FromSeconds(1))); // 自分は待たない
            Assert.True(EditorRestart.WaitForExit(0, TimeSpan.FromSeconds(1)));
            Assert.True(EditorRestart.WaitForExit(-1, TimeSpan.FromSeconds(1)));
        }

        [Fact]
        public void WaitForExit_WaitsForARealProcess_AndTimesOutWhenItKeepsRunning()
        {
            using Process process = Process.Start(new ProcessStartInfo
            {
                FileName = "cmd.exe",
                Arguments = "/c pause",
                UseShellExecute = false,
                RedirectStandardInput = true,
                CreateNoWindow = true,
            })!;
            try
            {
                // 生きている間はタイムアウトする(= 永久に止まらない)。
                Assert.False(EditorRestart.WaitForExit(process.Id, TimeSpan.FromMilliseconds(300)));

                process.Kill(entireProcessTree: true);
                Assert.True(EditorRestart.WaitForExit(process.Id, TimeSpan.FromSeconds(10)));
            }
            finally
            {
                if (!process.HasExited)
                {
                    process.Kill(entireProcessTree: true);
                }
            }
        }

        [Fact]
        public void WaitTimeout_IsBounded()
        {
            // 古い方が終了に失敗しても、新しい方が無言で止まり続けないこと。
            Assert.InRange(EditorRestart.WaitTimeout, TimeSpan.FromSeconds(1), TimeSpan.FromMinutes(5));
        }
    }
}
