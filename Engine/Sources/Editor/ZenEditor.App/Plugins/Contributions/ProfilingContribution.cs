using System;
using System.Diagnostics;
using ZenEditor.App.Config;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Settings;
using ZenEditor.UI;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// Tools メニューの「Open Tracy Profiler」。Tracy の **GUI** を起動するだけのコマンド。
    ///
    /// <para>
    /// 引数は渡さない: Tracy GUI は起動すると localhost のクライアント(= 計装済みランタイム)を
    /// 自動検出して一覧に出すので、接続先を指定する必要がない。
    /// GUI 本体は同梱していない(クライアントと版が一致していないと接続できないため。解決規則は
    /// <see cref="TracyProfilerLocator"/>、明示指定は Runtime ▸ Profiling ▸ Tracy profiler exe)。
    /// なお GPU タイムラインを見るには設定の GPU profiler = Tracy でランタイムを起動し直す必要がある
    /// (CPU 側は Debug 構成のコンパイル時トグル。<c>RuntimeSettings.GpuProfiler</c> の説明を参照)。
    /// </para>
    /// </summary>
    internal sealed class ProfilingContribution : IModuleContribution
    {
        private const string OpenTracyCommandId = "Tools.OpenTracy";

        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly IConfigService _config;
        private readonly IToastService _toasts;

        public ProfilingContribution(
            ICommandRegistry commands,
            IMenuService menus,
            IConfigService config,
            IToastService toasts)
        {
            _commands = commands;
            _menus = menus;
            _config = config;
            _toasts = toasts;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = OpenTracyCommandId,
                Title = "Open Tracy Profiler",
                Category = "Tools",
                ExternallyInvocable = true, // CLI からも開ける(zen command invoke Tools.OpenTracy)
                Execute = _ => OpenTracy(),
            });

            // Tools サブメニューは先に作った contribution が作っている場合もある(AddSubMenu は冪等)。
            _menus.Menu(MenuIds.MainMenu).Section("Tools")
                .AddSubMenu("Tools", "MainMenu/Tools", "Tools", order: 500);
            _menus.Menu("MainMenu/Tools").Label("Tools").Section()
                .Add(OpenTracyCommandId);
        }

        private void OpenTracy()
        {
            // 設定は都度読み直す(設定画面で exe を指定した直後にもう一度押す、が普通の流れなので)。
            TracyProfilerLocator.Result resolved = TracyProfilerLocator.Resolve(_config.Load<RuntimeSettings>());
            if (!resolved.Found)
            {
                ShowSettingsError(resolved.Reason);
                return;
            }

            try
            {
                // UseShellExecute=true: GUI アプリなのでエディタの標準入出力を継がせない
                // (継ぐと Tracy の終了までハンドルが残る)。作業ディレクトリは exe の場所。
                using Process? process = Process.Start(new ProcessStartInfo(resolved.ExePath)
                {
                    UseShellExecute = true,
                    WorkingDirectory = System.IO.Path.GetDirectoryName(resolved.ExePath) ?? string.Empty,
                });
                if (process is null)
                {
                    ShowSettingsError($"Tracy を起動できませんでした: {resolved.ExePath}");
                    return;
                }

                // 起動できても**版が違えば接続だけが失敗する**(GUI の版は exe から読めないので事前検証できない)。
                // 繋がらなかったときに原因へ辿り着けるよう、必要な版をここで一度言っておく。
                _toasts.Show(new Toast
                {
                    Message = $"Tracy GUI を起動しました。クライアントは v{TracyProfilerLocator.ClientVersion} です"
                        + "(GUI が別版だと接続できません)。",
                    Severity = ToastSeverity.Info,
                });
            }
            catch (Exception ex)
            {
                ShowSettingsError($"Tracy を起動できませんでした: {ex.Message}");
            }
        }

        /// <summary>失敗はすべて「exe を指定すれば直る」ので、設定画面への導線を必ず付ける。</summary>
        internal void ShowSettingsError(string message)
        {
            _toasts.Show(new Toast
            {
                Message = message,
                Severity = ToastSeverity.Error,
                LinkText = "設定を開く",
                OnLinkClick = () => _commands.TryInvoke("Editor.Preferences", new CommandContext { Parameter = typeof(RuntimeSettings) }),
            });
        }
    }
}
