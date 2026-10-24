using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Services
{
    /// <summary>進行中の長時間処理 1 件のスナップショット(ステータスバー表示用)。</summary>
    public readonly record struct ProgressSnapshot(Guid Id, string Title, string Status, int Current, int Total)
    {
        /// <summary>件数が判っているか(false = 不確定=スピナー表示)。 </summary>
        public bool IsDeterminate => Total > 0;
    }

    /// <summary>
    /// 長時間処理(FBX インポート / マテリアル cook = Slang コンパイル / テクスチャ cook = BC 圧縮 等)の
    /// 進捗を出すハンドル。<see cref="Report"/> で更新し、<see cref="IDisposable.Dispose"/> で終了する
    /// (using スコープで自動終了)。任意スレッドから呼べる(ホスト側で UI マーシャリング)。
    /// </summary>
    public interface IProgressHandle : IDisposable
    {
        /// <summary>進捗を更新する。total &gt; 0 で確定バー、0 で不確定スピナー。</summary>
        void Report(string status, int current = 0, int total = 0);
    }

    /// <summary>
    /// 長時間処理の進捗ハブ(<see cref="IToastService"/> と同型)。任意の層が <see cref="Begin"/> で処理を開始し、
    /// ホスト(MainWindow のステータスバー)が <see cref="Changed"/> を購読して <see cref="ActiveOperations"/> を表示する。
    /// 発火は任意スレッド — UI 側でマーシャリングすること。複数処理の同時進行に対応する。
    /// </summary>
    public interface IProgressService
    {
        /// <summary>処理を 1 件開始し、更新用ハンドルを返す(Dispose で終了)。 </summary>
        IProgressHandle Begin(string title);

        /// <summary>進行中の処理一覧(新しい更新順は問わない。ホストが表示対象を選ぶ)。 </summary>
        IReadOnlyList<ProgressSnapshot> ActiveOperations { get; }

        /// <summary>進行状態が変化したとき(開始/更新/終了)。任意スレッドから発火。 </summary>
        event Action? Changed;
    }
}
