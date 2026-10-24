using System;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// <see cref="IToastService"/> の既定実装。状態は持たず、購読者(オーバーレイ)へ流すだけの薄いハブ。
    /// 表示件数の上限や自動消滅の管理はホスト側(ViewModel)が行う(<see cref="ILogService"/>/ログパネルと同じ責務分担)。
    /// </summary>
    public sealed class ToastService : IToastService
    {
        public event Action<Toast>? Shown;

        public void Show(Toast toast)
        {
            ArgumentNullException.ThrowIfNull(toast);
            Shown?.Invoke(toast);
        }

        public void Show(string message, ToastSeverity severity = ToastSeverity.Info) =>
            Show(new Toast { Message = message, Severity = severity });
    }
}
