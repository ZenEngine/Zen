using System;
using System.Collections.Generic;
using ZenEditor.Effect.Editing;
using ZenEditor.UndoRedo;

namespace ZenEditor.EffectEditor.Properties
{
    /// <summary>
    /// 共通の詳細パネルの編集(<c>PropertyHandle</c> → <c>PropertyEditSession</c>)を <see cref="EffectDocument"/> の Undo へつなぐ橋渡し。
    /// Effect の Undo の記録係は Document(1 操作 / 1 ジェスチャ = 全体スナップショット 1 件)なので、ここは記録しない:
    /// <list type="bullet">
    ///   <item><see cref="Execute"/> = 変更を当てて通知するだけ(当てる先の入れ物が Document の操作を呼び、Document が記録する)。</item>
    ///   <item><see cref="BeginTransaction"/> = Document のジェスチャ(スクラブ・ピッカー窓の開閉を 1 件にまとめる)。
    ///   Commit = 確定、Rollback = 開始時へ戻す(Undo に積まない)。</item>
    /// </list>
    /// 履歴そのもの(Undo / Redo / 保存点)は持たない。それらは VM の <c>UndoRedoHistory</c> が Document の編集を積む。
    /// </summary>
    public sealed class EffectDocumentHistory : IUndoRedo
    {
        private readonly EffectDocument _document;

        public EffectDocumentHistory(EffectDocument document) => _document = document;

        public bool IsRestoring => false;

        public void Execute(IUndoChange change)
        {
            change.Redo();
            (change as IUndoChangeNotification)?.NotifyApplied(UndoOrigin.Edit);
        }

        public IUndoTransaction BeginTransaction(string label, bool coalesce = false)
        {
            _document.BeginGesture();
            return new Gesture(_document, label);
        }

        private sealed class Gesture : IUndoTransaction
        {
            private readonly EffectDocument _document;
            private readonly string _label;
            private bool _done;

            public Gesture(EffectDocument document, string label)
            {
                _document = document;
                _label = label;
            }

            public void Commit() => Finish(cancel: false);

            public void Rollback() => Finish(cancel: true);

            public void Dispose() => Finish(cancel: true);

            private void Finish(bool cancel)
            {
                if (_done)
                {
                    return;
                }
                _done = true;
                _document.EndGesture(_label, cancel); // 既に閉じていれば(ビュー側のジェスチャが先に閉じた)何もしない
            }
        }

        // ---- 履歴そのものは持たない(Document と VM の UndoRedoHistory の仕事)----

        public bool CanUndo => false;
        public bool CanRedo => false;
        public bool IsDirty => false;
        public bool IsFaulted => false;
        public IReadOnlyList<HistoryEntry> History => Array.Empty<HistoryEntry>();
        public int AppliedCount => 0;
        public IReadOnlyList<Exception> ObserverErrors => Array.Empty<Exception>();
        public event Action? Changed { add { } remove { } }
        public event Action<UndoCompletedEventArgs>? Completed { add { } remove { } }
        public event Action<Exception>? ObserverFailed { add { } remove { } }

        public void Record(IUndoChange change) => throw Unsupported();
        public void Push(string label, Action undo, Action redo, bool affectsContent = true) => throw Unsupported();
        public void BeginBatch(string label) => throw Unsupported();
        public void EndBatch() => throw Unsupported();
        public IDisposable BeginScope(string label) => throw Unsupported();
        public IDisposable BeginCoalescingScope(string label) => throw Unsupported();
        public void Undo() => throw Unsupported();
        public void Redo() => throw Unsupported();
        public void JumpTo(int appliedCount) => throw Unsupported();
        public void Clear() => throw Unsupported();
        public SavePoint CaptureSavePoint() => throw Unsupported();
        public void MarkSaved(SavePoint savePoint) => throw Unsupported();

        private static NotSupportedException Unsupported() =>
            new("Effect の Undo は EffectDocument が記録する(この橋渡しは編集の適用とジェスチャだけ)。");
    }
}
