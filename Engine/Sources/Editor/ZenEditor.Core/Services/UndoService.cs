using System;
using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// <see cref="IUndoService"/> の既定実装。可逆操作スタック + Batch(束ね)+ 適用中ガード。
    /// 各操作はラベルを持ち、履歴(<see cref="History"/>)として一覧・任意地点へジャンプできる。
    /// (Command/Memento の自前実装。外部コードは流用していない)
    /// </summary>
    /// <remarks>
    /// public なのは、**ドキュメント型エディタが自分専用の履歴を持てる**ようにするため
    /// (Prefab の窓で Ctrl+Z を押してシーンの編集が巻き戻る、という事故を避ける)。
    /// 本体のシーン用インスタンスは DI(<see cref="IUndoService"/>)から共有される。
    /// </remarks>
    public sealed class UndoService : IUndoService
    {
        private readonly struct Entry
        {
            public readonly string Label;
            public readonly Action Undo;
            public readonly Action Redo;
            public Entry(string label, Action undo, Action redo) { Label = label; Undo = undo; Redo = redo; }
        }

        private readonly Stack<Entry> _undo = new();
        private readonly Stack<Entry> _redo = new();

        // Batch 中に貯める操作(undo は逆順、redo は順方向で実行)。
        private List<Entry>? _batch;
        private string _batchLabel = string.Empty;
        private int _batchDepth;

        public bool CanUndo => _undo.Count > 0;
        public bool CanRedo => _redo.Count > 0;
        public bool IsRestoring { get; private set; }

        public event Action? Changed;

        public void Push(string label, Action undo, Action redo)
        {
            if (IsRestoring)
            {
                return; // 適用中の副次変更は記録しない
            }
            if (_batch != null)
            {
                _batch.Add(new Entry(label, undo, redo));
                return;
            }
            _undo.Push(new Entry(label, undo, redo));
            _redo.Clear();
            Changed?.Invoke();
        }

        public void BeginBatch(string label)
        {
            if (_batchDepth++ == 0)
            {
                _batch = new List<Entry>();
                _batchLabel = label; // 束ね全体の表示ラベル(最外の begin が決める)。
            }
        }

        public IDisposable BeginScope(string label)
        {
            BeginBatch(label);
            return new BatchScope(this);
        }

        public void EndBatch()
        {
            if (_batchDepth == 0)
            {
                return;
            }
            if (--_batchDepth > 0)
            {
                return;
            }

            List<Entry> items = _batch ?? new List<Entry>();
            _batch = null;
            if (items.Count == 0)
            {
                return;
            }

            // 束ねを1件の可逆操作に畳む。
            void UndoAll()
            {
                for (int i = items.Count - 1; i >= 0; i--)
                {
                    items[i].Undo();
                }
            }
            void RedoAll()
            {
                foreach (Entry e in items)
                {
                    e.Redo();
                }
            }
            _undo.Push(new Entry(_batchLabel, UndoAll, RedoAll));
            _redo.Clear();
            Changed?.Invoke();
        }

        public void Undo()
        {
            if (_batch != null || _undo.Count == 0)
            {
                return;
            }
            UndoCore();
            Changed?.Invoke();
        }

        public void Redo()
        {
            if (_batch != null || _redo.Count == 0)
            {
                return;
            }
            RedoCore();
            Changed?.Invoke();
        }

        public void Clear()
        {
            _undo.Clear();
            _redo.Clear();
            Changed?.Invoke();
        }

        // ===== 履歴 =====

        /// <summary>適用済み(古い→新しい)に続けて、やり直し可能な操作を時系列順で並べた全履歴。</summary>
        public IReadOnlyList<HistoryEntry> History
        {
            get
            {
                var list = new List<HistoryEntry>(_undo.Count + _redo.Count);
                // _undo は top→bottom。Reverse で bottom→top = 適用の時系列。
                foreach (Entry e in _undo.Reverse())
                {
                    list.Add(new HistoryEntry(e.Label));
                }
                // _redo は top→bottom = やり直しの時系列(次に redo される順)。
                foreach (Entry e in _redo)
                {
                    list.Add(new HistoryEntry(e.Label));
                }
                return list;
            }
        }

        /// <summary>現在の適用済み操作数。History の [0, AppliedCount) が適用済み、以降がやり直し可能。</summary>
        public int AppliedCount => _undo.Count;

        /// <summary>適用済み操作数が <paramref name="appliedCount"/> になるまで Undo/Redo する(履歴の任意地点へ)。</summary>
        public void JumpTo(int appliedCount)
        {
            if (_batch != null)
            {
                return;
            }
            int total = _undo.Count + _redo.Count;
            int target = Math.Clamp(appliedCount, 0, total);

            bool changed = false;
            while (_undo.Count > target) { UndoCore(); changed = true; }
            while (_undo.Count < target) { RedoCore(); changed = true; }
            if (changed)
            {
                Changed?.Invoke();
            }
        }

        private void UndoCore()
        {
            Entry e = _undo.Pop();
            IsRestoring = true;
            try { e.Undo(); }
            finally { IsRestoring = false; }
            _redo.Push(e);
        }

        private void RedoCore()
        {
            Entry e = _redo.Pop();
            IsRestoring = true;
            try { e.Redo(); }
            finally { IsRestoring = false; }
            _undo.Push(e);
        }

        /// <summary>BeginScope の戻り値。Dispose で 1 度だけ EndBatch を呼ぶ(多重 Dispose 安全)。</summary>
        private sealed class BatchScope : IDisposable
        {
            private UndoService? _owner;

            public BatchScope(UndoService owner) => _owner = owner;

            public void Dispose()
            {
                // null 化で多重 Dispose を無害化(ネスト時に内側を二重 Dispose しても
                // 外側を巻き込んで早期 EndBatch しないようにする)。
                UndoService? owner = _owner;
                _owner = null;
                owner?.EndBatch();
            }
        }
    }
}
