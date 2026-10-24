using System;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Controls;
using ZenEditor.Core.Modules;
using ZenEditor.UI;

namespace ZenEditor.Platform.Windows.Ui
{
    /// <summary>
    /// Windows 固有の**エディタ UI** 向けサービス(画面スポイト等)を登録するモジュール。
    /// Editor kind なので、ヘッドレスホスト(CLI)の Runtime 走査では組み立てられない(Avalonia の Window を作る)。
    /// 非 Windows では何もしない(汎用ウィジェット側は provider が無ければスポイトボタンを隠す)。
    /// </summary>
    [Module(ModuleKind.Editor)]
    public sealed class WindowsEditorPlatformModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            if (!OperatingSystem.IsWindowsVersionAtLeast(5))
            {
                return;
            }
            services.AddSingleton<IScreenColorProvider, Win32ScreenColorProvider>();
            services.AddSingleton<IShellService, WindowsShellService>();
        }
    }
}
