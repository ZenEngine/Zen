using System;
using System.Threading;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Threading;
using ZenEditor.Operations.Editor;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.App.Operations
{
    /// <summary>
    /// Operations 基盤へ Avalonia 固有の 2 点(UI スレッド実行・シャットダウン)を供給する。
    /// ZenEditor.Operations.Editor 自体は Avalonia を知らない。
    /// </summary>
    internal sealed class AvaloniaOperationsBridge : IMainThreadInvoker, IEditorLifetime
    {
        public Task<T> InvokeAsync<T>(Func<Task<T>> func, CancellationToken cancellation)
            => Dispatcher.UIThread.InvokeAsync(func, DispatcherPriority.Normal, cancellation).GetTask().Unwrap();

        public bool RequestShutdown()
        {
            if (Application.Current?.ApplicationLifetime is not IClassicDesktopStyleApplicationLifetime desktop)
            {
                return false;
            }
            // 応答を返してから閉じる(要求の処理中に listener を落とさない)。
            Dispatcher.UIThread.Post(() => desktop.Shutdown(), DispatcherPriority.Background);
            return true;
        }
    }
}
