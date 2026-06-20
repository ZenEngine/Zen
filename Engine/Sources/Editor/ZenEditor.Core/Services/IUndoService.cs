using System;
using System.Collections.Generic;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// エディタ共通の Undo/Redo サービス。可逆操作(undo/redo の Action ペア)のスタック。
    /// Command + Memento パターンの最小実装。複数操作を1単位に束ねる Batch と、
    /// Undo/Redo 適用中の再記録を防ぐ <see cref="IsRestoring"/> を持つ。
    /// </summary>
    /// <summary>履歴1件の表示用エントリ。</summary>
    public readonly record struct HistoryEntry(string Label);

    public interface IUndoService
    {
        bool CanUndo { get; }
        bool CanRedo { get; }

        /// <summary>全履歴(適用済み:古→新 → やり直し可能:時系列)。履歴パネル表示用。</summary>
        IReadOnlyList<HistoryEntry> History { get; }

        /// <summary>適用済み操作数。<see cref="History"/> の境界(これ未満=適用済み)。</summary>
        int AppliedCount { get; }

        /// <summary>適用済み数が指定値になるまで Undo/Redo して履歴の任意地点へ移動する。</summary>
        void JumpTo(int appliedCount);

        /// <summary>Undo/Redo 適用中(この間の編集は記録しない)。</summary>
        bool IsRestoring { get; }

        /// <summary>CanUndo/CanRedo が変化したとき。</summary>
        event Action? Changed;

        /// <summary>可逆操作を記録する(redo は既に適用済みの前提)。</summary>
        void Push(string label, Action undo, Action redo);

        /// <summary>
        /// 以降の Push を1単位に束ねる(ネスト可)。begin/end が別の呼び出し点に跨る場合
        /// (イベントの開始/終了など)向けの下位 API。字句スコープで閉じられるなら
        /// <see cref="BeginScope"/> を使う方が例外安全。
        /// </summary>
        void BeginBatch(string label);

        /// <summary>束ねを終える。中身があれば1件の Undo として確定。</summary>
        void EndBatch();

        /// <summary>
        /// <c>using</c> で束ねるスコープ。Dispose 時に <see cref="EndBatch"/> を呼ぶ(RAII)。
        /// 途中で例外が飛んでも確実に閉じるため、字句スコープではこちらを推奨。
        /// </summary>
        IDisposable BeginScope(string label);

        void Undo();
        void Redo();
        void Clear();
    }
}
