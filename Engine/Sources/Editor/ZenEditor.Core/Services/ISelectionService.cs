using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.UndoRedo;

namespace ZenEditor.Core.Services
{
    /// <summary>
    /// エディタ全体の「現在の選択」を保持する単一の真実。
    /// Outliner が選択ペイロード(各 <see cref="Assets.Entity.Payload"/>)を publish し、
    /// Details パネル等が購読する。エディタ-オーソリタティブなので選択もエディタ側が持つ。
    /// ペイロードの型は層non依存(object)。消費側(DetailPanel)が自分の型へキャストする。
    /// </summary>
    public interface ISelectionService
    {
        IReadOnlyList<object> Selection { get; }

        /// <summary>
        /// 選択を差し替える。<paramref name="source"/> は変更を起こした主体(Outliner / Runtime 等)。
        /// 購読側は自分が起こした変更(source == this)を無視してフィードバックループを防ぐ。
        /// </summary>
        void SetSelection(IEnumerable<object> payloads, object? source = null);

        void Clear(object? source = null);

        /// <summary>選択が変化したとき(引数は変更元)。</summary>
        event Action<object?>? Changed;
    }

    public sealed class SelectionService : ISelectionService
    {
        private readonly IUndoRedo? _undo;
        private IReadOnlyList<object> _selection = Array.Empty<object>();

        public SelectionService(IUndoRedo? undo = null) => _undo = undo;

        public IReadOnlyList<object> Selection => _selection;

        public void SetSelection(IEnumerable<object> payloads, object? source = null)
        {
            var next = payloads?.Where(p => p != null).ToList() ?? new List<object>();
            if (SameSelection(_selection, next))
            {
                return; // 変化なし(エコー含む)は記録も通知もしない。
            }

            if (_undo != null && !_undo.IsRestoring)
            {
                _undo.Execute(new SelectionChange(this, _selection, next, source));
            }
            else
            {
                _selection = next;
                NotifyChanged(source);
            }
        }

        public void Clear(object? source = null) => SetSelection(Array.Empty<object>(), source);

        public event Action<object?>? Changed;

        private void NotifyChanged(object? source)
        {
            List<Exception>? failures = null;
            if (Changed != null)
            {
                foreach (Action<object?> observer in Changed.GetInvocationList())
                {
                    try { observer(source); }
                    catch (Exception exception) { (failures ??= new()).Add(exception); }
                }
            }
            if (failures != null)
            {
                throw new AggregateException("Selection observers failed.", failures);
            }
        }

        private sealed class SelectionChange(SelectionService owner, IReadOnlyList<object> before,
            IReadOnlyList<object> after, object? source) : IUndoChange, IUndoChangeNotification
        {
            public string Label => "Selection Change";
            public bool AffectsContent => false;
            public void Undo() => owner._selection = before;
            public void Redo() => owner._selection = after;
            public void NotifyApplied(UndoOrigin origin) =>
                owner.NotifyChanged(origin == UndoOrigin.Edit ? source : null);
        }

        /// <summary>順序非依存で同一選択かを判定する(参照同一性ベース)。</summary>
        private static bool SameSelection(IReadOnlyList<object> a, IReadOnlyList<object> b)
        {
            if (a.Count != b.Count)
            {
                return false;
            }
            if (a.Count == 0)
            {
                return true;
            }
            var set = new HashSet<object>(a, ReferenceEqualityComparer.Instance);
            foreach (object item in b)
            {
                if (!set.Contains(item))
                {
                    return false;
                }
            }
            return true;
        }
    }
}
