using System;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.Platform.Windows
{
    /// <summary>
    /// Windows 固有のサービス実装を登録するモジュール。Core は BCL 実装を既定登録しているので、
    /// ここでは Windows 上でのみ高速版へ差し替える(後勝ち)。非 Windows では何もしない。
    /// ホスト(App/CLI)がこのアセンブリを参照して出力へ同梱すれば <see cref="ModuleDiscovery"/> が拾う。
    /// </summary>
    [Module(ModuleKind.Runtime)]
    public sealed class WindowsPlatformModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            if (!OperatingSystem.IsWindows())
            {
                return;
            }
            services.AddSingleton<IDirectoryEnumerator, Win32DirectoryEnumerator>();
        }
    }
}
