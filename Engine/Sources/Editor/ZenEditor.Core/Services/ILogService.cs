using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// エディタ全体のログ集約ハブ。各ソース(エディタ自身 / Python / ランタイム gRPC / ファイル追尾)が
    /// ここへ流し込み、ログウィンドウが購読して表示する。
    /// メモリを抑えるため直近 <see cref="Capacity"/> 件のリングバッファで保持する。
    /// </summary>
    public interface ILogService
    {
        /// <summary>保持する最大件数(超えた分は古い順に破棄)。</summary>
        int Capacity { get; }

        /// <summary>現在保持しているログのスナップショット(購読開始時の初期表示用)。</summary>
        IReadOnlyList<LogEntry> Snapshot();

        /// <summary>ログを追加する(スレッドセーフ)。</summary>
        void Log(LogEntry entry);

        /// <summary>簡易ログ。</summary>
        void Log(LogLevel level, string message, string category = "", string source = "Editor");

        /// <summary>全消去。</summary>
        void Clear();

        /// <summary>1 件追加されたとき(任意スレッドから発火。UI 側でマーシャリングすること)。</summary>
        event Action<LogEntry>? Added;

        /// <summary>消去されたとき。</summary>
        event Action? Cleared;
    }
}
