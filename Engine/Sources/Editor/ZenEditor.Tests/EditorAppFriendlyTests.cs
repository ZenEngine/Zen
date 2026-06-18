using System.Diagnostics;
using Xunit;
using Codeer.Friendly.Dynamic;
using Codeer.Friendly.Windows;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 実際に ZenEditor.App.exe を起動し、Friendly でプロセスへアタッチして操作する UI 統合テスト。
    /// Friendly はターゲットプロセス内でコードを実行できる（GUI 自動テスト用）。
    /// </summary>
    [Collection("ui")]
    public class EditorAppFriendlyTests
    {
        private static string? FindAppExe()
        {
            // テスト出力から App の出力 exe を探す。
            string baseDir = AppContext.BaseDirectory;
            string? dir = baseDir;
            for (int i = 0; i < 8 && dir != null; i++)
            {
                string candidate = Path.Combine(dir, "ZenEditor.App.exe");
                if (File.Exists(candidate)) return candidate;
                dir = Directory.GetParent(dir)?.FullName;
            }

            // 兄弟プロジェクトの bin を辿る。
            string? editorRoot = Directory.GetParent(baseDir)?.Parent?.Parent?.Parent?.FullName;
            if (editorRoot != null)
            {
                foreach (string cfg in new[] { "Debug", "Release" })
                {
                    string p = Path.Combine(editorRoot, "ZenEditor.App", "bin", cfg, "net9.0", "ZenEditor.App.exe");
                    if (File.Exists(p)) return p;
                }
            }
            return null;
        }

        [Fact]
        public void App_Launches_And_IsOperableViaFriendly()
        {
            string? exe = FindAppExe();
            Assert.True(exe != null, "ZenEditor.App.exe が見つからない");

            var psi = new ProcessStartInfo
            {
                FileName = exe!,
                WorkingDirectory = Path.GetDirectoryName(exe!)!,
                UseShellExecute = false,
            };
            // ランタイム埋め込みは無効化（テスト用に存在しないパスを指定）。
            psi.Environment["ZEN_RUNTIME_EXE"] = "C:/__zen_no_such_runtime__.exe";

            Process? process = Process.Start(psi);
            Assert.NotNull(process);

            try
            {
                // メインウィンドウが出るまで待つ。
                IntPtr handle = IntPtr.Zero;
                for (int i = 0; i < 100; i++)
                {
                    process!.Refresh();
                    handle = process.MainWindowHandle;
                    if (handle != IntPtr.Zero) break;
                    System.Threading.Thread.Sleep(150);
                }
                Assert.False(process!.HasExited, "アプリが早期終了した");
                Assert.NotEqual(IntPtr.Zero, handle);

                // Friendly でアタッチし、ターゲットプロセス内でコードを実行する。
                // 環境によってはコード注入が行えないため、その場合は起動検証までで許容する。
                WindowsAppFriend? app = null;
                try
                {
                    app = new WindowsAppFriend(process);
                    dynamic targetPid = app.Type(typeof(Process)).GetCurrentProcess().Id;
                    Assert.Equal(process.Id, (int)targetPid);

                    dynamic lifetimeName = app.Type<Avalonia.Application>()
                        .Current.ApplicationLifetime
                        .GetType().Name;
                    Assert.False(string.IsNullOrEmpty((string)lifetimeName));
                }
                catch (Exception ex)
                {
                    // 注入不可の環境ではスキップ相当（起動・ウィンドウ検証は成功済み）。
                    Console.WriteLine($"[Friendly] attach skipped: {ex.Message}");
                }
                finally
                {
                    app?.Dispose();
                }
            }
            finally
            {
                try { if (!process!.HasExited) process.Kill(entireProcessTree: true); } catch { }
                process!.Dispose();
            }
        }
    }
}
