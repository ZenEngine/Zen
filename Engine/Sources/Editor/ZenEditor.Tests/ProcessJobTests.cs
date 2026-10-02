using System;
using System.Diagnostics;
using Xunit;
using ZenEditor.Platform.Windows;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <see cref="ProcessJob"/>: 子だけ止めても残る孫(子が起動したツール)まで、Job ごと止めて「空」を確かめられる
    /// (ベンチの親が cold の一時キャッシュを片付けてよいかの根拠)。
    /// </summary>
    public sealed class ProcessJobTests
    {
        [Fact]
        public void Terminate_StopsGrandchildrenThatOutliveTheChild()
        {
            if (!OperatingSystem.IsWindows())
            {
                return;
            }
            // 子 = コマンドプロセッサ、孫 = ping(30 秒ほど生きる)。コマンドプロセッサの場所は環境変数から引く(固定パスにしない)。
            string shell = Environment.GetEnvironmentVariable("ComSpec")
                ?? throw new InvalidOperationException("ComSpec is not set");
            using ProcessJob job = ProcessJob.CreateKillOnClose();
            var start = new ProcessStartInfo(shell) { UseShellExecute = false, CreateNoWindow = true };
            start.ArgumentList.Add("/c");
            start.ArgumentList.Add("ping -n 30 127.0.0.1 >nul");
            using Process child = Process.Start(start)!;
            job.Assign(child);

            // 孫(ping)が起動して Job の中が 2 つになるのを待つ。
            var watch = Stopwatch.StartNew();
            while (job.ActiveProcesses < 2 && watch.Elapsed < TimeSpan.FromSeconds(10))
            {
                System.Threading.Thread.Sleep(20);
            }
            Assert.True(job.ActiveProcesses >= 2, "the grandchild did not start inside the job");

            child.Kill(entireProcessTree: false); // 子だけ止める = 孫は残る(Windows は親の終了で子を止めない)
            child.WaitForExit();
            Assert.True(job.ActiveProcesses >= 1, "the grandchild should still be alive after only the child was killed");

            job.Terminate();
            Assert.True(job.WaitUntilEmpty(TimeSpan.FromSeconds(10)));
            Assert.Equal(0, job.ActiveProcesses);
        }
    }
}
