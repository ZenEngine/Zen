using System;

namespace ZenEditor.Core.Services
{
    /// <summary>トーストの重大度(色分け)。C++/C# の IPC で共有する数値(0=Info..3=Error)。</summary>
    public enum ToastSeverity
    {
        Info = 0,
        Success = 1,
        Warning = 2,
        Error = 3,
    }

    /// <summary>
    /// エディタ内トースト通知1件。<see cref="LinkText"/> と <see cref="OnLinkClick"/> が両方あるとき、
    /// クリック可能なリンクを表示する(例: GPUキャプチャの .wpix を OS 関連付けアプリで開く)。
    /// <see cref="Duration"/> 経過で自動的に消える(<see cref="TimeSpan.Zero"/> は手動で閉じるまで残す)。
    /// </summary>
    public sealed class Toast
    {
        public Guid Id { get; } = Guid.NewGuid();

        public required string Message { get; init; }

        public ToastSeverity Severity { get; init; } = ToastSeverity.Info;

        /// <summary>リンクの表示文字列(null/空ならリンクなし)。</summary>
        public string? LinkText { get; init; }

        /// <summary>リンククリック時の動作(UI スレッドで呼ばれる)。null ならリンクなし。</summary>
        public Action? OnLinkClick { get; init; }

        /// <summary>自動消滅までの時間(既定 8 秒。Zero で自動消滅しない)。</summary>
        public TimeSpan Duration { get; init; } = TimeSpan.FromSeconds(8);
    }

    /// <summary>
    /// エディタ内トースト通知のハブ(OS 通知ではない)。任意の層が <see cref="Show(Toast)"/> で通知を出し、
    /// ホスト(MainWindow のオーバーレイ)が <see cref="Shown"/> を購読して表示する。<see cref="ILogService"/> と同型
    /// (発火は任意スレッド・UI 側でマーシャリングすること)。ランタイムの通知 IPC やエディタ内イベントの共通出口。
    /// </summary>
    public interface IToastService
    {
        /// <summary>トーストを1件出す。</summary>
        void Show(Toast toast);

        /// <summary>簡易版(リンクなし)。</summary>
        void Show(string message, ToastSeverity severity = ToastSeverity.Info);

        /// <summary>トーストが出されたとき(任意スレッドから発火。UI 側でマーシャリングすること)。</summary>
        event Action<Toast>? Shown;
    }
}
