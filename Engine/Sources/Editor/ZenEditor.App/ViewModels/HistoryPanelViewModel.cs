using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using Avalonia.Threading;
using CommunityToolkit.Mvvm.ComponentModel;
using CommunityToolkit.Mvvm.Input;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;

namespace ZenEditor.App.ViewModels
{
    /// <summary>履歴1行。クリックでその地点へジャンプする。</summary>
    public sealed class HistoryRow
    {
        public HistoryRow(string label, int target, bool isCurrent, bool isUndone)
        {
            Label = label;
            Target = target;
            IsCurrent = isCurrent;
            IsUndone = isUndone;
        }

        public string Label { get; }

        /// <summary>この行を選ぶと「適用済み操作数」をこの値にする(JumpTo)。</summary>
        public int Target { get; }

        /// <summary>現在地。</summary>
        public bool IsCurrent { get; }

        /// <summary>未適用(やり直し可能側)= グレーアウト。</summary>
        public bool IsUndone { get; }
    }

    /// <summary>
    /// Undo 履歴パネル。<see cref="IUndoRedo.History"/> を一覧し、行クリックで
    /// <see cref="IUndoRedo.JumpTo"/> により任意地点へ移動する。
    /// </summary>
    public sealed partial class HistoryPanelViewModel : ObservableObject, IDisposable
    {
        private readonly IUndoRedo _undo;

        public ObservableCollection<HistoryRow> Rows { get; } = new();

        public HistoryPanelViewModel(IUndoRedo undo)
        {
            _undo = undo;
            _undo.Changed += OnChanged;
            Rebuild();
        }

        private void OnChanged() => Dispatcher.UIThread.Post(Rebuild);

        private void Rebuild()
        {
            Rows.Clear();
            IReadOnlyList<HistoryEntry> history = _undo.History;
            int applied = _undo.AppliedCount;

            // 先頭は「初期状態」(全 Undo 後)。
            Rows.Add(new HistoryRow("(initial state)", target: 0, isCurrent: applied == 0, isUndone: false));

            for (int i = 0; i < history.Count; i++)
            {
                int target = i + 1;
                string label = string.IsNullOrEmpty(history[i].Label) ? "Edit" : history[i].Label;
                Rows.Add(new HistoryRow(label, target, isCurrent: target == applied, isUndone: target > applied));
            }
        }

        [RelayCommand]
        private void Jump(HistoryRow? row)
        {
            if (row != null)
            {
                _undo.JumpTo(row.Target);
            }
        }

        public void Dispose() => _undo.Changed -= OnChanged;
    }
}
