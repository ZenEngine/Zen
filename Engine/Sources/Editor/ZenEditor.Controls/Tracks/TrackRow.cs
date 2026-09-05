using System;
using System.Collections;
using System.Collections.Generic;

namespace ZenEditor.Controls.Tracks
{
    /// <summary>行の健全性(見出し列が色とアイコンで示す)。意味づけはホスト。</summary>
    public enum TrackRowStatus : byte
    {
        Normal,
        Warning,
        Error,
    }

    /// <summary>
    /// トラック領域の 1 行。名前 + 子行 + (任意で)キー列 / 区間列。
    /// 行の意味(バインディング・トラック種別…)はホストが <see cref="Tag"/> に持たせる — ここは並びと見た目の情報だけ。
    /// キー列を持たない親行はドープシートの慣例どおり子孫のキーを「まとめキー」として表示・移動できる。
    /// </summary>
    public sealed class TrackRow
    {
        private string _name;
        private TrackRowStatus _status;
        private string? _statusText;
        private bool _expanded = true;
        private bool _locked;
        private bool _muted;
        private double? _heightOverride;

        public TrackRow(string name, ITrackKeyChannel? keys = null, ITrackSectionChannel? sections = null, int colorIndex = 0)
        {
            _name = name;
            Keys = keys;
            Sections = sections;
            ColorIndex = colorIndex;
            Children = new TrackRowCollection(this);
        }

        public string Name
        {
            get => _name;
            set { if (_name != value) { _name = value; NotifyChanged(); } }
        }

        public int ColorIndex { get; set; }
        public object? Tag { get; set; }
        public ITrackKeyChannel? Keys { get; }
        public ITrackSectionChannel? Sections { get; }
        public TrackRowCollection Children { get; }
        public TrackRow? Parent { get; internal set; }
        /// <summary>所属ツリー(ルート集合)。ツリーに入っていなければ null。</summary>
        public TrackRowCollection? Tree { get; internal set; }

        public bool IsExpanded
        {
            get => _expanded;
            set { if (_expanded != value) { _expanded = value; NotifyChanged(); } }
        }

        /// <summary>編集不可(表示・選択は可)。</summary>
        public bool IsLocked
        {
            get => _locked;
            set { if (_locked != value) { _locked = value; NotifyChanged(); } }
        }

        /// <summary>ミュート(評価から外す印。表示だけ薄くなる)。</summary>
        public bool IsMuted
        {
            get => _muted;
            set { if (_muted != value) { _muted = value; NotifyChanged(); } }
        }

        /// <summary>行の高さ(null = <see cref="TrackAreaState.RowHeight"/>)。</summary>
        public double? HeightOverride
        {
            get => _heightOverride;
            set { if (_heightOverride != value) { _heightOverride = value; NotifyChanged(); } }
        }

        /// <summary>健全性(Error = 参照切れなど。値欄は無効化される)。</summary>
        public TrackRowStatus Status
        {
            get => _status;
            set { if (_status != value) { _status = value; NotifyChanged(); } }
        }

        /// <summary>状態の理由(ツールチップ)。</summary>
        public string? StatusText
        {
            get => _statusText;
            set { if (_statusText != value) { _statusText = value; NotifyChanged(); } }
        }

        public bool HasChildren => Children.Count > 0;
        /// <summary>自前のキー列を持たず子を持つ = 子孫のキーをまとめて見せる行。</summary>
        public bool ShowsSummaryKeys => Keys == null && Children.Count > 0;

        public int Depth
        {
            get
            {
                int d = 0;
                for (TrackRow? p = Parent; p != null; p = p.Parent) { d++; }
                return d;
            }
        }

        public IEnumerable<TrackRow> Descendants()
        {
            foreach (TrackRow c in Children)
            {
                yield return c;
                foreach (TrackRow d in c.Descendants()) { yield return d; }
            }
        }

        /// <summary>自分と子孫(深さ優先・前順)。</summary>
        public IEnumerable<TrackRow> SelfAndDescendants()
        {
            yield return this;
            foreach (TrackRow d in Descendants()) { yield return d; }
        }

        public bool IsDescendantOf(TrackRow row)
        {
            for (TrackRow? p = Parent; p != null; p = p.Parent)
            {
                if (ReferenceEquals(p, row)) { return true; }
            }
            return false;
        }

        internal void NotifyChanged() => Tree?.RaiseChanged();
    }

    /// <summary>
    /// 行の並び(ルート = <see cref="TrackAreaState.Rows"/>、または各行の <see cref="TrackRow.Children"/>)。
    /// 追加/削除でサブツリー全体の <see cref="TrackRow.Tree"/> を付け替え、変更はルート集合の <see cref="Changed"/> に集約する。
    /// </summary>
    public sealed class TrackRowCollection : IReadOnlyList<TrackRow>
    {
        private readonly List<TrackRow> _rows = new();
        private readonly TrackRow? _owner;

        internal TrackRowCollection(TrackRow? owner)
        {
            _owner = owner;
        }

        /// <summary>ルート集合だけが発火する。</summary>
        public event Action? Changed;

        public int Count => _rows.Count;
        public TrackRow this[int index] => _rows[index];
        public TrackRow? Owner => _owner;

        private TrackRowCollection? Root => _owner == null ? this : _owner.Tree;

        public void Add(TrackRow row) => Insert(_rows.Count, row);

        public void Insert(int index, TrackRow row)
        {
            if (row.Parent != null || row.Tree != null) { throw new InvalidOperationException("row already belongs to a tree"); }
            _rows.Insert(index, row);
            row.Parent = _owner;
            Attach(row, Root);
            RaiseChanged();
        }

        public bool Remove(TrackRow row)
        {
            int i = _rows.IndexOf(row);
            if (i < 0) { return false; }
            RemoveAt(i);
            return true;
        }

        public void RemoveAt(int index)
        {
            TrackRow row = _rows[index];
            _rows.RemoveAt(index);
            row.Parent = null;
            Attach(row, null);
            RaiseChanged();
        }

        public void Move(int from, int to)
        {
            if (from == to) { return; }
            TrackRow row = _rows[from];
            _rows.RemoveAt(from);
            _rows.Insert(to, row);
            RaiseChanged();
        }

        public void Clear()
        {
            if (_rows.Count == 0) { return; }
            foreach (TrackRow r in _rows)
            {
                r.Parent = null;
                Attach(r, null);
            }
            _rows.Clear();
            RaiseChanged();
        }

        public int IndexOf(TrackRow row) => _rows.IndexOf(row);

        public IEnumerator<TrackRow> GetEnumerator() => _rows.GetEnumerator();
        IEnumerator IEnumerable.GetEnumerator() => GetEnumerator();

        internal void RaiseChanged()
        {
            TrackRowCollection? root = Root;
            if (root == null) { return; }
            if (ReferenceEquals(root, this)) { Changed?.Invoke(); } else { root.RaiseChanged(); }
        }

        private static void Attach(TrackRow row, TrackRowCollection? tree)
        {
            row.Tree = tree;
            foreach (TrackRow c in row.Children) { Attach(c, tree); }
        }
    }
}
