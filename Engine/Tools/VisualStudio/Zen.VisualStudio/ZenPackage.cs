using System;
using System.Runtime.InteropServices;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.VisualStudio.Shell;

namespace Zen.VisualStudio
{
    /// <summary>
    /// Zen 拡張のパッケージ本体(Docs/Design/VisualStudioExtension.md)。
    /// コマンドが最初に呼ばれたときにだけ読み込まれる(自動ロードしない = VS の起動を遅くしない)。
    /// </summary>
    [PackageRegistration(UseManagedResourcesOnly = true, AllowsBackgroundLoading = true)]
    [InstalledProductRegistration("Zen Tools for Visual Studio", "Attach the .NET debugger to a running Zen runtime.", "0.1")]
    [ProvideMenuResource("Menus.ctmenu", 1)]
    [Guid(PackageGuidString)]
    public sealed class ZenPackage : AsyncPackage
    {
        /// <summary>ZenCommands.vsct の guidZenPackage と一致させる。</summary>
        public const string PackageGuidString = "7D3F6C2A-1B4E-4C8A-9E21-5A0C3B7F9D14";

        protected override async Task InitializeAsync(CancellationToken cancellationToken, IProgress<ServiceProgressData> progress)
        {
            await base.InitializeAsync(cancellationToken, progress);
            // コマンドの登録は UI スレッドで(IMenuCommandService は UI スレッド専用)。
            await JoinableTaskFactory.SwitchToMainThreadAsync(cancellationToken);
            await AttachToZenCommand.InitializeAsync(this);
        }
    }
}
