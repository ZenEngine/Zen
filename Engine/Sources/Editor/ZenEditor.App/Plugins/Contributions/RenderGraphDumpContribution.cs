using System;
using System.Diagnostics;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.App.Shell;
using ZenEditor.Core;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// Tools メニューの「RenderGraph Dump (HTML)」。ワンボタンで
    ///  1) ランタイムへコンソールコマンド <c>rendergraph.dump</c> を送信(既存の ConsoleCommand フレーム)
    ///  2) ランタイムが次フレームに書く <c>Engine/Saved/RenderGraphDump.json</c> の更新をポーリングで待機
    ///  3) <c>Tools/RenderGraphViewer</c> で HTML へ変換し、既定ブラウザで開く
    /// を行う。dump は「次フレームで出力」の非同期なので、完了はファイル mtime の変化で検出する
    /// (ランタイム→エディタの完了通知フレームは現状無い)。
    /// </summary>
    internal sealed class RenderGraphDumpContribution : IModuleContribution
    {
        private const string CommandId = "Tools.RenderGraphDump";

        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly RuntimeChannel _channel;
        private readonly IToastService _toasts;

        public RenderGraphDumpContribution(
            ICommandRegistry commands,
            IMenuService menus,
            RuntimeChannel channel,
            IToastService toasts)
        {
            _commands = commands;
            _menus = menus;
            _channel = channel;
            _toasts = toasts;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = CommandId,
                Title = "RenderGraph Dump (HTML)",
                Category = "Tools",
                Execute = ctx => { _ = DumpAndOpenAsync(); },
            });

            _menus.Menu(MenuIds.MainMenu).Section("Tools")
                .AddSubMenu("Tools", "MainMenu/Tools", "Tools", order: 500);
            _menus.Menu("MainMenu/Tools").Label("Tools").Section()
                .Add(CommandId);
        }

        private async Task DumpAndOpenAsync()
        {
            // ランタイムは --project 経由で Paths::ProjectSavedDirectory() = {Project}/Saved へ書く。
            // エディタの SavedDir もプロジェクトロード時は {Project}/Saved なので一致する
            // (EditorPaths.EngineDir はエディタ bin = AppContext.BaseDirectory なので保存先には使えない)。
            string savedDir = EditorPaths.SavedDir;
            string jsonPath = Path.Combine(savedDir, "RenderGraphDump.json");
            DateTime before = File.Exists(jsonPath) ? File.GetLastWriteTimeUtc(jsonPath) : DateTime.MinValue;

            try
            {
                await _channel.SendConsoleCommandAsync("rendergraph.dump");
            }
            catch (Exception ex)
            {
                ShowError($"ランタイムへ送信できませんでした(未接続?): {ex.Message}");
                return;
            }

            // 次フレームで書かれる JSON を待つ(最大 5 秒)。
            bool updated = false;
            for (int i = 0; i < 50; i++)
            {
                await Task.Delay(100);
                if (File.Exists(jsonPath) && File.GetLastWriteTimeUtc(jsonPath) > before)
                {
                    updated = true;
                    break;
                }
            }
            if (!updated)
            {
                ShowError($"ダンプが出力されませんでした(ランタイム未接続/停止中?): {jsonPath}");
                return;
            }
            await Task.Delay(100); // 書き込み完了の猶予

            // RenderGraphViewer は Engine/binaries/tools へデプロイされる(csproj の OutputPath。
            // Sharpmake.Application.exe 等と同じ場所)= **実エンジンルート**基準(SavedDir とは別系統)。
            string viewerExe = Path.Combine(ResolveEngineDir(),
                "binaries", "tools", "RenderGraphViewer.exe");
            if (!File.Exists(viewerExe))
            {
                ShowError($"RenderGraphViewer が見つかりません(要ビルド): {viewerExe}");
                return;
            }

            string htmlPath = Path.ChangeExtension(jsonPath, ".html");
            try
            {
                var startInfo = new ProcessStartInfo(viewerExe)
                {
                    UseShellExecute = false,
                    CreateNoWindow = true,
                };
                startInfo.ArgumentList.Add(jsonPath);
                startInfo.ArgumentList.Add("-o");
                startInfo.ArgumentList.Add(htmlPath);
                startInfo.ArgumentList.Add("--no-open"); // ブラウザ起動はエディタ側で行う(失敗時のトースト制御のため)
                using Process? process = Process.Start(startInfo);
                if (process is null)
                {
                    ShowError("RenderGraphViewer を起動できませんでした。");
                    return;
                }
                await process.WaitForExitAsync();
                if (process.ExitCode != 0)
                {
                    ShowError($"HTML 変換に失敗しました(exit={process.ExitCode})。");
                    return;
                }
            }
            catch (Exception ex)
            {
                ShowError($"HTML 変換に失敗しました: {ex.Message}");
                return;
            }

            if (OperatingSystem.IsWindows())
            {
                WindowsExplorer.Open(htmlPath); // 既定ブラウザで開く
            }
            _toasts.Show(new Toast
            {
                Message = "RenderGraph dump を HTML 化しました",
                Severity = ToastSeverity.Success,
                LinkText = "再度開く",
                OnLinkClick = () =>
                {
                    if (OperatingSystem.IsWindows())
                    {
                        WindowsExplorer.Open(htmlPath);
                    }
                },
            });
        }

        private void ShowError(string message)
        {
            _toasts.Show(new Toast { Message = message, Severity = ToastSeverity.Error });
        }

        /// <summary>
        /// RenderGraphViewer(Engine/Tools 配下)を見つけるための **実エンジンルート**。
        /// <see cref="EditorPaths.EngineDir"/> はエディタ bin(AppContext.BaseDirectory)なので使えない。
        /// ランタイムの <c>RuntimeLocator</c> と同じく「<c>binaries/win64</c> を含む祖先」を上方向探索する。
        /// </summary>
        private static string ResolveEngineDir()
        {
            for (DirectoryInfo? d = new DirectoryInfo(AppContext.BaseDirectory); d != null; d = d.Parent)
            {
                if (Directory.Exists(Path.Combine(d.FullName, "binaries", "win64")))
                {
                    return d.FullName;
                }
            }
            return AppContext.BaseDirectory;
        }
    }
}
