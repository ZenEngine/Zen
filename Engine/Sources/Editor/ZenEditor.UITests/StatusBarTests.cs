using System.IO;
using System.Runtime.CompilerServices;
using Avalonia.Headless.XUnit;
using Avalonia.Threading;
using Xunit;
using ZenEditor.App.ViewModels;
using ZenEditor.Core.Services;

namespace ZenEditor.UITests
{
    /// <summary>
    /// ステータスバーは常設(cook 等の処理の始まり・終わりでレイアウトがずれない)。処理が無いときは「準備完了」だけを出し、
    /// 終わった処理の文言や件数を残さない。
    /// </summary>
    public sealed class StatusBarTests
    {
        private static string ThisDirectory([CallerFilePath] string thisFile = "") => Path.GetDirectoryName(thisFile)!;

        [AvaloniaFact]
        public void IdleShowsReady_BusyShowsTheOperation_AndReturnsToReadyWithoutLeftovers()
        {
            var progress = new ProgressService();
            var bar = new StatusBarViewModel(progress);
            Assert.False(bar.IsBusy);
            Assert.Equal(StatusBarViewModel.IdleTitle, bar.Title);

            using (IProgressHandle cook = progress.Begin("Cook"))
            {
                cook.Report("M_Brick", 3, 10);
                Dispatcher.UIThread.RunJobs();
                Assert.True(bar.IsBusy);
                Assert.Equal("Cook", bar.Title);
                Assert.Equal("3/10", bar.CountText);
            }
            Dispatcher.UIThread.RunJobs();

            Assert.False(bar.IsBusy);
            Assert.Equal(StatusBarViewModel.IdleTitle, bar.Title);
            Assert.Equal(string.Empty, bar.Status);
            Assert.Equal(string.Empty, bar.CountText);
        }

        /// <summary>バー自体は処理の有無で消えない(消えるのは進捗の棒だけ)= 下端の高さが常に同じ。</summary>
        [AvaloniaFact]
        public void MainWindowStatusBar_IsNotHiddenWhileIdle()
        {
            string xaml = File.ReadAllText(Path.Combine(ThisDirectory(), "..", "ZenEditor.App", "MainWindow.axaml"));
            int start = xaml.IndexOf("x:Name=\"StatusBarHost\"", System.StringComparison.Ordinal);
            Assert.True(start >= 0, "StatusBarHost が見つからない");
            int tagEnd = xaml.IndexOf('>', start);
            Assert.DoesNotContain("IsVisible", xaml.Substring(start, tagEnd - start));
        }
    }
}
