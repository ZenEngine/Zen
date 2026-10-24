using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Controls.Tracks
{
    public enum TrackHitKind : byte
    {
        None,
        /// <summary>行の上だが、キー/区間には当たっていない。</summary>
        Row,
        Key,
        /// <summary>親行のまとめキー(子孫の同時刻キーの集合)。Id = tick。</summary>
        SummaryKey,
        SectionBody,
        SectionStart,
        SectionEnd,
    }

    public readonly record struct TrackHit(TrackHitKind Kind, TrackRow? Row, long Id, long Tick)
    {
        public static readonly TrackHit None = new(TrackHitKind.None, null, 0, 0);
        public bool IsNone => Kind == TrackHitKind.None;
        public bool IsItem => Kind is TrackHitKind.Key or TrackHitKind.SummaryKey or TrackHitKind.SectionBody or TrackHitKind.SectionStart or TrackHitKind.SectionEnd;
        public bool IsSection => Kind is TrackHitKind.SectionBody or TrackHitKind.SectionStart or TrackHitKind.SectionEnd;
    }

    public enum TrackItemKind : byte
    {
        Key,
        /// <summary>Id = tick。</summary>
        SummaryKey,
        Section,
    }

    /// <summary>選択・クリップボードが指す 1 項目(行 + 種別 + Id)。</summary>
    public readonly record struct TrackItemRef(TrackRow Row, TrackItemKind Kind, long Id);

    public enum TrackGesture : byte
    {
        None,
        /// <summary>押下済み・しきい値未満。</summary>
        Pending,
        MoveItems,
        ResizeSectionStart,
        ResizeSectionEnd,
        BoxSelect,
    }

    /// <summary>可視行 1 本の配置(Y は内容座標 = スクロール前)。</summary>
    public readonly record struct TrackRowLayout(TrackRow Row, int Depth, double Y, double Height)
    {
        public double CenterY => Y + Height / 2;
        public double Bottom => Y + Height;
    }

    /// <summary>コピーされた 1 項目。時刻は先頭項目からの相対 tick。区間は長さも持つ。</summary>
    public readonly record struct TrackClipItem(TrackRow Row, TrackItemKind Kind, long Tick, long Length, string? Label, object? Payload);

    /// <summary>コピー結果(アプリ内)。<see cref="TrackAreaState.Paste"/> へ渡す。区間の Payload は参照共有。</summary>
    public sealed class TrackClipboard
    {
        public TrackClipboard(IReadOnlyList<TrackClipItem> items, long originTick)
        {
            Items = items;
            OriginTick = originTick;
        }

        public IReadOnlyList<TrackClipItem> Items { get; }
        public long OriginTick { get; }
        public bool IsEmpty => Items.Count == 0;
    }

    /// <summary>
    /// トラック領域(ドープシート + 区間)の編集状態。UI 非依存 — 入力はピクセル座標で受け、描画は <see cref="TrackAreaView"/>、
    /// 行の見出しは <see cref="TrackHeaderView"/>。時間軸 <see cref="TimeViewport"/> はルーラ・カーブエディタと共有する。
    /// <list type="bullet">
    ///   <item>座標: x = 時間軸ピクセル(ビューポート左端 = 0)、y = ビュー内ピクセル(スクロール適用後)。行配置は <see cref="VisibleRows"/>。</item>
    ///   <item>ジェスチャ: 項目の移動(選択全部が同じ delta で動く。tick は <see cref="TimeViewport.SnapMode"/> で丸め)、
    ///   区間端のリサイズ、矩形選択。1 ジェスチャは <see cref="EditStarted"/>/<see cref="EditEnded"/> で括る。</item>
    ///   <item>移動先に未選択キーがあるキーは動かない(置換で消さない)。区間の重なり規則はチャンネルが詰める。</item>
    ///   <item>行の選択(<see cref="SelectedRows"/>)は項目の選択と独立。「再生ヘッドへキー挿入」の対象は行選択 → 項目の行の順。</item>
    /// </list>
    /// </summary>
    public sealed class TrackAreaState
    {
        private readonly HashSet<TrackItemRef> _selection = new();
        private readonly HashSet<TrackRow> _selectedRows = new();
        private readonly List<(ITrackKeyChannel Ch, uint Id, long Tick)> _moveKeys = new();
        private readonly List<(ITrackSectionChannel Ch, uint Id, TrackSection Orig)> _moveSections = new();
        private readonly List<(TrackRow Row, long Tick)> _moveSummary = new();
        private readonly List<ITrackKeyChannel> _keySubs = new();
        private readonly List<ITrackSectionChannel> _sectionSubs = new();
        private List<TrackRowLayout>? _layout;
        private double _contentHeight;
        private double _rowHeight = 24;
        private double _verticalOffset;
        private double _pixelHeight = 1;
        private TrackGesture _gesture;
        private TrackHit _downHit;
        private TrackItemRef _downRef;
        private double _downX, _downY;
        private long _anchorTick;
        private long _lastDelta;
        private bool _downCtrl, _downShift;
        private (ITrackSectionChannel Ch, uint Id, TrackSection Orig) _resize;
        private double _boxX0, _boxY0, _boxX1, _boxY1;
        private bool _boxActive;
        private bool _editOpen;
        private bool _applying;

        public TrackAreaState(TimeViewport time)
        {
            Time = time;
            Rows = new TrackRowCollection(null);
            Rows.Changed += OnRowsChanged;
            time.Changed += Invalidate;
        }

        public TimeViewport Time { get; }
        public TrackRowCollection Rows { get; }

        /// <summary>行の既定高さ(px)。</summary>
        public double RowHeight
        {
            get => _rowHeight;
            set { if (_rowHeight != value) { _rowHeight = Math.Max(4, value); InvalidateLayout(); } }
        }

        /// <summary>ビューの高さ(px)。ビューが流し込む。</summary>
        public double PixelHeight
        {
            get => _pixelHeight;
            set { if (_pixelHeight != value) { _pixelHeight = Math.Max(1, value); ClampOffset(); Invalidate(); } }
        }

        /// <summary>縦スクロール量(内容座標の先頭がビュー上端からどれだけ上か)。</summary>
        public double VerticalOffset
        {
            get => _verticalOffset;
            set
            {
                EnsureLayout();
                double v = Math.Clamp(value, 0, Math.Max(0, _contentHeight - _pixelHeight));
                if (_verticalOffset != v) { _verticalOffset = v; Invalidate(); }
            }
        }

        public double ContentHeight { get { EnsureLayout(); return _contentHeight; } }
        public IReadOnlyList<TrackRowLayout> VisibleRows { get { EnsureLayout(); return _layout!; } }

        public double KeyHitRadius { get; set; } = 6;
        public double EdgeHitWidth { get; set; } = 5;
        public double DragThreshold { get; set; } = 3;
        /// <summary>ダブルクリック等で作る区間の長さ(null = 1 秒)。</summary>
        public long? DefaultSectionLength { get; set; }
        public long DefaultSectionLengthTicks => Math.Max(1, DefaultSectionLength ?? (long)Math.Round(Time.Rate.TicksPerSecond));

        public TrackGesture Gesture => _gesture;
        public bool IsEditing => _editOpen;
        public IReadOnlyCollection<TrackItemRef> Selection => _selection;
        public bool HasSelection => _selection.Count > 0;
        public IReadOnlyCollection<TrackRow> SelectedRows => _selectedRows;
        public TrackRow? FocusedRow { get; private set; }
        public (double X0, double Y0, double X1, double Y1)? SelectionBox =>
            _boxActive ? (Math.Min(_boxX0, _boxX1), Math.Min(_boxY0, _boxY1), Math.Max(_boxX0, _boxX1), Math.Max(_boxY0, _boxY1)) : null;

        public event Action? Invalidated;
        public event Action? SelectionChanged;
        public event Action? RowSelectionChanged;
        /// <summary>行ツリーの構造/属性変更(名前・展開・ロック…)。</summary>
        public event Action? RowsChanged;
        public event Action? EditStarted;
        public event Action<bool>? EditEnded;

        // ---- 行の配置 ----

        private void OnRowsChanged()
        {
            Resubscribe();
            PruneSelection();
            InvalidateLayout();
            RowsChanged?.Invoke();
        }

        private void Resubscribe()
        {
            foreach (ITrackKeyChannel k in _keySubs) { k.Changed -= OnChannelChanged; }
            foreach (ITrackSectionChannel s in _sectionSubs) { s.Changed -= OnChannelChanged; }
            _keySubs.Clear();
            _sectionSubs.Clear();
            foreach (TrackRow r in AllRows())
            {
                if (r.Keys != null && !_keySubs.Contains(r.Keys)) { _keySubs.Add(r.Keys); r.Keys.Changed += OnChannelChanged; }
                if (r.Sections != null && !_sectionSubs.Contains(r.Sections)) { _sectionSubs.Add(r.Sections); r.Sections.Changed += OnChannelChanged; }
            }
        }

        private void OnChannelChanged(TrackChange change)
        {
            if (!_applying) { PruneSelection(); }
            Invalidate();
        }

        private void InvalidateLayout()
        {
            _layout = null;
            Invalidate();
        }

        private void EnsureLayout()
        {
            if (_layout != null) { return; }
            var list = new List<TrackRowLayout>();
            double y = 0;
            foreach (TrackRow r in Rows) { Visit(r, 0, ref y, list); }
            _layout = list;
            _contentHeight = y;
            ClampOffset();
        }

        private void Visit(TrackRow row, int depth, ref double y, List<TrackRowLayout> list)
        {
            double h = row.HeightOverride ?? _rowHeight;
            list.Add(new TrackRowLayout(row, depth, y, h));
            y += h;
            if (!row.IsExpanded) { return; }
            foreach (TrackRow c in row.Children) { Visit(c, depth + 1, ref y, list); }
        }

        private void ClampOffset()
        {
            if (_layout == null) { return; }
            _verticalOffset = Math.Clamp(_verticalOffset, 0, Math.Max(0, _contentHeight - _pixelHeight));
        }

        /// <summary>ツリー全行(深さ優先)。折りたたみに関係なく列挙する。</summary>
        public IEnumerable<TrackRow> AllRows()
        {
            foreach (TrackRow r in Rows)
            {
                foreach (TrackRow x in r.SelfAndDescendants()) { yield return x; }
            }
        }

        /// <summary>ビュー座標 y にある可視行。</summary>
        public TrackRowLayout? RowAt(double y)
        {
            double cy = y + _verticalOffset;
            foreach (TrackRowLayout l in VisibleRows)
            {
                if (cy >= l.Y && cy < l.Bottom) { return l; }
            }
            return null;
        }

        public TrackRowLayout? LayoutOf(TrackRow row)
        {
            foreach (TrackRowLayout l in VisibleRows)
            {
                if (ReferenceEquals(l.Row, row)) { return l; }
            }
            return null;
        }

        /// <summary>行の中心 y(ビュー座標)。可視でなければ null。</summary>
        public double? RowCenterY(TrackRow row)
        {
            TrackRowLayout? l = LayoutOf(row);
            return l.HasValue ? l.Value.CenterY - _verticalOffset : null;
        }

        public void ScrollBy(double deltaPixels) => VerticalOffset += deltaPixels;

        public void EnsureRowVisible(TrackRow row)
        {
            for (TrackRow? p = row.Parent; p != null; p = p.Parent) { p.IsExpanded = true; }
            TrackRowLayout? l = LayoutOf(row);
            if (!l.HasValue) { return; }
            if (l.Value.Y < _verticalOffset) { VerticalOffset = l.Value.Y; }
            else if (l.Value.Bottom > _verticalOffset + _pixelHeight) { VerticalOffset = l.Value.Bottom - _pixelHeight; }
        }

        public void ToggleExpanded(TrackRow row) => row.IsExpanded = !row.IsExpanded;

        public void ExpandAll()
        {
            foreach (TrackRow r in AllRows()) { if (r.HasChildren) { r.IsExpanded = true; } }
        }

        public void CollapseAll()
        {
            foreach (TrackRow r in AllRows()) { if (r.HasChildren) { r.IsExpanded = false; } }
        }

        /// <summary>まとめキーの tick 集合(子孫のキー列の和)。</summary>
        public IReadOnlyList<long> SummaryTicks(TrackRow row)
        {
            var set = new SortedSet<long>();
            foreach (TrackRow d in row.Descendants())
            {
                if (d.Keys == null) { continue; }
                foreach (TrackKey k in d.Keys.Keys) { set.Add(k.Tick); }
            }
            return set.ToList();
        }

        // ---- 項目の参照 ----

        public bool TryGetItemRange(TrackItemRef r, out long start, out long end)
        {
            switch (r.Kind)
            {
                case TrackItemKind.Key:
                    if (r.Row.Keys != null && r.Row.Keys.TryGetKey((uint)r.Id, out TrackKey k)) { start = end = k.Tick; return true; }
                    break;
                case TrackItemKind.SummaryKey:
                    if (SummaryExists(r.Row, r.Id)) { start = end = r.Id; return true; }
                    break;
                case TrackItemKind.Section:
                    if (r.Row.Sections != null && r.Row.Sections.TryGetSection((uint)r.Id, out TrackSection s)) { start = s.Start; end = s.End; return true; }
                    break;
            }
            start = end = 0;
            return false;
        }

        private static bool SummaryExists(TrackRow row, long tick)
        {
            foreach (TrackRow d in row.Descendants())
            {
                if (d.Keys == null) { continue; }
                foreach (TrackKey k in d.Keys.Keys) { if (k.Tick == tick) { return true; } }
            }
            return false;
        }

        private static TrackItemRef ToRef(in TrackHit hit) => hit.Kind switch
        {
            TrackHitKind.Key => new TrackItemRef(hit.Row!, TrackItemKind.Key, hit.Id),
            TrackHitKind.SummaryKey => new TrackItemRef(hit.Row!, TrackItemKind.SummaryKey, hit.Id),
            _ => new TrackItemRef(hit.Row!, TrackItemKind.Section, hit.Id),
        };

        // ---- 選択 ----

        public bool IsSelected(TrackItemRef r) => _selection.Contains(r);

        public void ClearSelection()
        {
            if (_selection.Count == 0) { return; }
            _selection.Clear();
            RaiseSelectionChanged();
        }

        public void Select(TrackItemRef r, bool additive = false)
        {
            if (!additive) { _selection.Clear(); }
            _selection.Add(r);
            RaiseSelectionChanged();
        }

        public void SelectMany(IEnumerable<TrackItemRef> refs, bool additive = false)
        {
            if (!additive) { _selection.Clear(); }
            foreach (TrackItemRef r in refs) { _selection.Add(r); }
            RaiseSelectionChanged();
        }

        public void ToggleSelect(TrackItemRef r)
        {
            if (!_selection.Remove(r)) { _selection.Add(r); }
            RaiseSelectionChanged();
        }

        /// <summary>可視行の全項目。</summary>
        public void SelectAll()
        {
            _selection.Clear();
            foreach (TrackRowLayout l in VisibleRows) { AddRowItems(l.Row, _selection); }
            RaiseSelectionChanged();
        }

        private void AddRowItems(TrackRow row, HashSet<TrackItemRef> into)
        {
            if (row.Keys != null)
            {
                foreach (TrackKey k in row.Keys.Keys) { into.Add(new TrackItemRef(row, TrackItemKind.Key, k.Id)); }
            }
            else if (row.ShowsSummaryKeys)
            {
                foreach (long t in SummaryTicks(row)) { into.Add(new TrackItemRef(row, TrackItemKind.SummaryKey, t)); }
            }
            if (row.Sections != null)
            {
                foreach (TrackSection s in row.Sections.Sections) { into.Add(new TrackItemRef(row, TrackItemKind.Section, s.Id)); }
            }
        }

        /// <summary>矩形(ビュー座標)内の項目を選ぶ。キーは中心点、区間は範囲の重なりで判定。</summary>
        public void SelectInBox(double x0, double y0, double x1, double y1, bool additive)
        {
            if (x0 > x1) { (x0, x1) = (x1, x0); }
            if (y0 > y1) { (y0, y1) = (y1, y0); }
            if (!additive) { _selection.Clear(); }
            foreach (TrackRowLayout l in VisibleRows)
            {
                double top = l.Y - _verticalOffset, bottom = l.Bottom - _verticalOffset;
                if (bottom < y0 || top > y1) { continue; }
                TrackRow row = l.Row;
                if (row.Keys != null)
                {
                    foreach (TrackKey k in row.Keys.Keys)
                    {
                        double x = Time.TickToPixel(k.Tick);
                        if (x >= x0 && x <= x1) { _selection.Add(new TrackItemRef(row, TrackItemKind.Key, k.Id)); }
                    }
                }
                else if (row.ShowsSummaryKeys)
                {
                    foreach (long t in SummaryTicks(row))
                    {
                        double x = Time.TickToPixel(t);
                        if (x >= x0 && x <= x1) { _selection.Add(new TrackItemRef(row, TrackItemKind.SummaryKey, t)); }
                    }
                }
                if (row.Sections != null)
                {
                    foreach (TrackSection s in row.Sections.Sections)
                    {
                        double sx0 = Time.TickToPixel(s.Start), sx1 = Time.TickToPixel(s.End);
                        if (sx1 >= x0 && sx0 <= x1) { _selection.Add(new TrackItemRef(row, TrackItemKind.Section, s.Id)); }
                    }
                }
            }
            RaiseSelectionChanged();
        }

        private void PruneSelection()
        {
            int before = _selection.Count;
            _selection.RemoveWhere(r => r.Row.Tree != Rows || !TryGetItemRange(r, out _, out _));
            int rowsBefore = _selectedRows.Count;
            _selectedRows.RemoveWhere(r => r.Tree != Rows);
            if (FocusedRow != null && FocusedRow.Tree != Rows) { FocusedRow = null; }
            if (_selection.Count != before) { RaiseSelectionChanged(); }
            if (_selectedRows.Count != rowsBefore) { RowSelectionChanged?.Invoke(); }
        }

        private void RaiseSelectionChanged()
        {
            SelectionChanged?.Invoke();
            Invalidate();
        }

        public bool IsRowSelected(TrackRow row) => _selectedRows.Contains(row);

        public void SelectRow(TrackRow? row, bool additive = false)
        {
            if (!additive) { _selectedRows.Clear(); }
            if (row != null) { _selectedRows.Add(row); FocusedRow = row; }
            RowSelectionChanged?.Invoke();
            Invalidate();
        }

        public void ToggleRowSelect(TrackRow row)
        {
            if (!_selectedRows.Remove(row)) { _selectedRows.Add(row); FocusedRow = row; }
            RowSelectionChanged?.Invoke();
            Invalidate();
        }

        public void ClearRowSelection()
        {
            if (_selectedRows.Count == 0) { return; }
            _selectedRows.Clear();
            RowSelectionChanged?.Invoke();
            Invalidate();
        }

        // ---- ヒットテスト ----

        public TrackHit HitTest(double x, double y)
        {
            TrackRowLayout? lo = RowAt(y);
            if (!lo.HasValue) { return TrackHit.None; }
            TrackRowLayout l = lo.Value;
            TrackRow row = l.Row;
            double cy = l.CenterY - _verticalOffset;
            if (Math.Abs(y - cy) <= KeyHitRadius)
            {
                double best = KeyHitRadius + 1;
                TrackHit hit = TrackHit.None;
                if (row.Keys != null)
                {
                    foreach (TrackKey k in row.Keys.Keys)
                    {
                        double d = Math.Abs(Time.TickToPixel(k.Tick) - x);
                        if (d <= best) { best = d; hit = new TrackHit(TrackHitKind.Key, row, k.Id, k.Tick); }
                    }
                }
                else if (row.ShowsSummaryKeys)
                {
                    foreach (long t in SummaryTicks(row))
                    {
                        double d = Math.Abs(Time.TickToPixel(t) - x);
                        if (d <= best) { best = d; hit = new TrackHit(TrackHitKind.SummaryKey, row, t, t); }
                    }
                }
                if (!hit.IsNone) { return hit; }
            }
            if (row.Sections != null)
            {
                IReadOnlyList<TrackSection> list = row.Sections.Sections;
                // 端: 隣接区間が境界を共有するときはポインタの側で決める(境界より左 = 左区間の終端、境界以上 = 右区間の開始)。
                TrackHit edge = TrackHit.None;
                double edgeScore = double.MaxValue;
                foreach (TrackSection s in list)
                {
                    double x0 = Time.TickToPixel(s.Start), x1 = Time.TickToPixel(s.End);
                    if (x1 - x0 <= EdgeHitWidth * 3) { continue; }
                    double d0 = Math.Abs(x - x0), d1 = Math.Abs(x - x1);
                    if (d0 <= EdgeHitWidth)
                    {
                        double score = (x >= x0 ? 0 : 1) + d0 / EdgeHitWidth * 0.5;
                        if (score < edgeScore) { edgeScore = score; edge = new TrackHit(TrackHitKind.SectionStart, row, s.Id, s.Start); }
                    }
                    if (d1 <= EdgeHitWidth)
                    {
                        double score = (x < x1 ? 0 : 1) + d1 / EdgeHitWidth * 0.5;
                        if (score < edgeScore) { edgeScore = score; edge = new TrackHit(TrackHitKind.SectionEnd, row, s.Id, s.End); }
                    }
                }
                if (!edge.IsNone) { return edge; }
                for (int i = list.Count - 1; i >= 0; i--)
                {
                    TrackSection s = list[i];
                    double x0 = Time.TickToPixel(s.Start), x1 = Time.TickToPixel(s.End);
                    if (x >= x0 && x <= x1) { return new TrackHit(TrackHitKind.SectionBody, row, s.Id, s.Start); }
                }
            }
            return new TrackHit(TrackHitKind.Row, row, 0, Time.PixelToTickSnapped(x));
        }

        // ---- ジェスチャ ----

        /// <summary>押下。ジェスチャを始めたら true(ビューはキャプチャする)。</summary>
        public bool PointerDown(double x, double y, EditModifiers mods)
        {
            if (_gesture != TrackGesture.None) { return false; }
            _downCtrl = (mods & EditModifiers.Control) != 0;
            _downShift = (mods & EditModifiers.Shift) != 0;
            _downX = x;
            _downY = y;
            _lastDelta = 0;
            TrackHit hit = HitTest(x, y);
            _downHit = hit;
            if (hit.IsItem)
            {
                TrackItemRef r = ToRef(hit);
                _downRef = r;
                if (_downCtrl)
                {
                    ToggleSelect(r);
                    if (!IsSelected(r)) { return false; }
                }
                else if (_downShift) { Select(r, additive: true); }
                else if (!IsSelected(r)) { Select(r); }
                _anchorTick = hit.Tick;
                _gesture = TrackGesture.Pending;
                Invalidate();
                return true;
            }
            if (!_downCtrl && !_downShift) { ClearSelection(); }
            _gesture = TrackGesture.Pending;
            return true;
        }

        public void PointerMove(double x, double y) => PointerMove(x, y, EditModifiers.None);

        public void PointerMove(double x, double y, EditModifiers mods)
        {
            switch (_gesture)
            {
                case TrackGesture.Pending:
                    if (Math.Abs(x - _downX) < DragThreshold && Math.Abs(y - _downY) < DragThreshold) { return; }
                    if (!_downHit.IsItem)
                    {
                        _gesture = TrackGesture.BoxSelect;
                        _boxActive = true;
                        _boxX0 = _downX; _boxY0 = _downY; _boxX1 = x; _boxY1 = y;
                        Invalidate();
                        return;
                    }
                    if (_downHit.Row!.IsLocked) { _gesture = TrackGesture.None; return; }
                    if (_downHit.Kind is TrackHitKind.SectionStart or TrackHitKind.SectionEnd)
                    {
                        ITrackSectionChannel ch = _downHit.Row.Sections!;
                        if (!ch.TryGetSection((uint)_downHit.Id, out TrackSection orig)) { _gesture = TrackGesture.None; return; }
                        _resize = (ch, orig.Id, orig);
                        _gesture = _downHit.Kind == TrackHitKind.SectionStart ? TrackGesture.ResizeSectionStart : TrackGesture.ResizeSectionEnd;
                    }
                    else
                    {
                        BuildMoveSet();
                        _gesture = TrackGesture.MoveItems;
                    }
                    OpenEdit();
                    PointerMove(x, y, mods);
                    return;
                case TrackGesture.MoveItems:
                {
                    long target = Time.SnapToLong(_anchorTick + (x - _downX) * Time.TicksPerPixel);
                    ApplyMove(target - _anchorTick);
                    return;
                }
                case TrackGesture.ResizeSectionStart:
                case TrackGesture.ResizeSectionEnd:
                {
                    long edge = Time.SnapToLong(_anchorTick + (x - _downX) * Time.TicksPerPixel);
                    TrackSection o = _resize.Orig;
                    _applying = true;
                    if (_gesture == TrackGesture.ResizeSectionStart) { _resize.Ch.SetSectionRange(_resize.Id, Math.Min(edge, o.End - 1), o.End); }
                    else { _resize.Ch.SetSectionRange(_resize.Id, o.Start, Math.Max(edge, o.Start + 1)); }
                    _applying = false;
                    Invalidate();
                    return;
                }
                case TrackGesture.BoxSelect:
                    _boxX1 = x;
                    _boxY1 = y;
                    Invalidate();
                    return;
            }
        }

        public void PointerUp(double x, double y)
        {
            switch (_gesture)
            {
                case TrackGesture.Pending:
                    // 動かさずに離した: 複数選択の中の 1 つをクリック → それだけにする(修飾なし)。
                    if (_downHit.IsItem && !_downCtrl && !_downShift && _selection.Count > 1) { Select(_downRef); }
                    break;
                case TrackGesture.MoveItems:
                    ClearMoveSet();
                    CloseEdit(false);
                    break;
                case TrackGesture.ResizeSectionStart:
                case TrackGesture.ResizeSectionEnd:
                    CloseEdit(false);
                    break;
                case TrackGesture.BoxSelect:
                    _boxActive = false;
                    SelectInBox(_boxX0, _boxY0, x, y, _downShift || _downCtrl);
                    break;
            }
            _gesture = TrackGesture.None;
            Invalidate();
        }

        /// <summary>ジェスチャ取消(Esc / キャプチャ喪失)。変更は元へ戻す。</summary>
        public void Cancel()
        {
            switch (_gesture)
            {
                case TrackGesture.MoveItems:
                    ApplyMove(0);
                    ClearMoveSet();
                    CloseEdit(true);
                    break;
                case TrackGesture.ResizeSectionStart:
                case TrackGesture.ResizeSectionEnd:
                    _applying = true;
                    _resize.Ch.SetSectionRange(_resize.Id, _resize.Orig.Start, _resize.Orig.End);
                    _applying = false;
                    CloseEdit(true);
                    break;
                case TrackGesture.BoxSelect:
                    _boxActive = false;
                    break;
            }
            _gesture = TrackGesture.None;
            Invalidate();
        }

        // ---- 移動集合 ----

        private void BuildMoveSet()
        {
            ClearMoveSet();
            foreach (TrackItemRef r in _selection)
            {
                if (r.Row.IsLocked) { continue; }
                switch (r.Kind)
                {
                    case TrackItemKind.Key:
                        if (r.Row.Keys != null && r.Row.Keys.TryGetKey((uint)r.Id, out TrackKey k)) { _moveKeys.Add((r.Row.Keys, k.Id, k.Tick)); }
                        break;
                    case TrackItemKind.SummaryKey:
                        _moveSummary.Add((r.Row, r.Id));
                        foreach (TrackRow d in r.Row.Descendants())
                        {
                            if (d.Keys == null || d.IsLocked) { continue; }
                            foreach (TrackKey dk in d.Keys.Keys)
                            {
                                if (dk.Tick == r.Id && !_moveKeys.Contains((d.Keys, dk.Id, dk.Tick))) { _moveKeys.Add((d.Keys, dk.Id, dk.Tick)); }
                            }
                        }
                        break;
                    case TrackItemKind.Section:
                        if (r.Row.Sections != null && r.Row.Sections.TryGetSection((uint)r.Id, out TrackSection s)) { _moveSections.Add((r.Row.Sections, s.Id, s)); }
                        break;
                }
            }
            _lastDelta = 0;
        }

        private void ClearMoveSet()
        {
            _moveKeys.Clear();
            _moveSections.Clear();
            _moveSummary.Clear();
        }

        private bool IsMovingKey(ITrackKeyChannel ch, uint id)
        {
            foreach ((ITrackKeyChannel c, uint i, _) in _moveKeys)
            {
                if (ReferenceEquals(c, ch) && i == id) { return true; }
            }
            return false;
        }

        // 原位置 + delta の絶対配置。進行方向の先頭から順に置く(同じ集合内の衝突を避ける)。
        private void ApplyMove(long delta)
        {
            if (delta == _lastDelta) { return; }
            _applying = true;
            IEnumerable<(ITrackKeyChannel Ch, uint Id, long Tick)> keys = delta < 0 ? _moveKeys.OrderBy(m => m.Tick) : _moveKeys.OrderByDescending(m => m.Tick);
            foreach ((ITrackKeyChannel ch, uint id, long tick) in keys)
            {
                long target = tick + delta;
                bool blocked = false;
                foreach (TrackKey k in ch.Keys)
                {
                    if (k.Tick == target && k.Id != id && !IsMovingKey(ch, k.Id)) { blocked = true; break; }
                }
                if (!blocked) { ch.MoveKey(id, target); }
            }
            IEnumerable<(ITrackSectionChannel Ch, uint Id, TrackSection Orig)> sections =
                delta < 0 ? _moveSections.OrderBy(m => m.Orig.Start) : _moveSections.OrderByDescending(m => m.Orig.Start);
            foreach ((ITrackSectionChannel ch, uint id, TrackSection orig) in sections)
            {
                ch.MoveSection(id, orig.Start + delta);
            }
            if (_moveSummary.Count > 0)
            {
                foreach ((TrackRow row, long tick) in _moveSummary)
                {
                    _selection.Remove(new TrackItemRef(row, TrackItemKind.SummaryKey, tick + _lastDelta));
                    _selection.Add(new TrackItemRef(row, TrackItemKind.SummaryKey, tick + delta));
                }
                SelectionChanged?.Invoke();
            }
            _applying = false;
            _lastDelta = delta;
            Invalidate();
        }

        // ---- 編集操作 ----

        /// <summary>選択項目を delta tick 動かす(矢印キー等)。</summary>
        public void NudgeSelected(long deltaTicks)
        {
            if (_selection.Count == 0 || deltaTicks == 0) { return; }
            BuildMoveSet();
            using IDisposable edit = BeginEditScope();
            ApplyMove(deltaTicks);
            ClearMoveSet();
        }

        public int DeleteSelected()
        {
            if (_selection.Count == 0) { return 0; }
            var items = _selection.Where(r => !r.Row.IsLocked).ToList();
            if (items.Count == 0) { return 0; }
            using IDisposable edit = BeginEditScope();
            _applying = true;
            int n = 0;
            foreach (TrackItemRef r in items)
            {
                switch (r.Kind)
                {
                    case TrackItemKind.Key:
                        if (r.Row.Keys != null && r.Row.Keys.RemoveKey((uint)r.Id)) { n++; }
                        break;
                    case TrackItemKind.SummaryKey:
                        foreach (TrackRow d in r.Row.Descendants())
                        {
                            if (d.Keys == null || d.IsLocked) { continue; }
                            foreach (TrackKey k in d.Keys.Keys.Where(k => k.Tick == r.Id).ToList()) { d.Keys.RemoveKey(k.Id); }
                        }
                        n++;
                        break;
                    case TrackItemKind.Section:
                        if (r.Row.Sections != null && r.Row.Sections.RemoveSection((uint)r.Id)) { n++; }
                        break;
                }
            }
            _applying = false;
            foreach (TrackItemRef r in items) { _selection.Remove(r); }
            RaiseSelectionChanged();
            return n;
        }

        /// <summary>行へキーを打つ(まとめ行なら子孫全部)。追加したキーを選択し、その参照を返す。</summary>
        public TrackItemRef? AddKey(TrackRow row, long tick, string? label = null, bool select = true)
        {
            if (row.IsLocked) { return null; }
            TrackItemRef? added = null;
            using IDisposable edit = BeginEditScope();
            _applying = true;
            if (row.Keys != null)
            {
                uint id = row.Keys.AddKey(tick, label);
                if (id != 0) { added = new TrackItemRef(row, TrackItemKind.Key, id); }
            }
            else if (row.ShowsSummaryKeys)
            {
                bool any = false;
                foreach (TrackRow d in row.Descendants())
                {
                    if (d.Keys != null && !d.IsLocked && d.Keys.AddKey(tick, label) != 0) { any = true; }
                }
                if (any) { added = new TrackItemRef(row, TrackItemKind.SummaryKey, tick); }
            }
            _applying = false;
            if (added.HasValue && select) { Select(added.Value); } else { Invalidate(); }
            return added;
        }

        /// <summary>行へ区間を置く(end 省略 = <see cref="DefaultSectionLengthTicks"/>)。置けなければ null。</summary>
        public TrackItemRef? AddSection(TrackRow row, long start, long? end = null, string? label = null, object? payload = null, bool select = true)
        {
            if (row.IsLocked || row.Sections == null) { return null; }
            using IDisposable edit = BeginEditScope();
            _applying = true;
            uint id = row.Sections.AddSection(start, end ?? start + DefaultSectionLengthTicks, label, payload);
            _applying = false;
            if (id == 0) { Invalidate(); return null; }
            var r = new TrackItemRef(row, TrackItemKind.Section, id);
            if (select) { Select(r); } else { Invalidate(); }
            return r;
        }

        /// <summary>対象行(行選択 → 選択項目の行)へ tick にキーを打つ。打った数を返す。</summary>
        public int InsertKeysAtTick(long tick)
        {
            List<TrackRow> rows = _selectedRows.Count > 0
                ? _selectedRows.ToList()
                : _selection.Select(r => r.Row).Distinct().ToList();
            if (rows.Count == 0) { return 0; }
            var added = new List<TrackItemRef>();
            using IDisposable edit = BeginEditScope();
            foreach (TrackRow row in rows)
            {
                TrackItemRef? r = AddKey(row, tick, select: false);
                if (r.HasValue) { added.Add(r.Value); }
            }
            if (added.Count > 0) { SelectMany(added); }
            return added.Count;
        }

        public bool SetSectionRange(TrackItemRef r, long start, long end)
        {
            if (r.Kind != TrackItemKind.Section || r.Row.Sections == null || r.Row.IsLocked) { return false; }
            using IDisposable edit = BeginEditScope();
            _applying = true;
            bool ok = r.Row.Sections.SetSectionRange((uint)r.Id, start, end);
            _applying = false;
            Invalidate();
            return ok;
        }

        /// <summary>選択区間のうち tick を内側に含むものを 2 つに割る。割った数を返す。</summary>
        public int SplitSelectedSectionsAt(long tick)
        {
            var targets = new List<(TrackRow Row, TrackSection S)>();
            foreach (TrackItemRef r in _selection)
            {
                if (r.Kind != TrackItemKind.Section || r.Row.Sections == null || r.Row.IsLocked) { continue; }
                if (r.Row.Sections.TryGetSection((uint)r.Id, out TrackSection s) && tick > s.Start && tick < s.End) { targets.Add((r.Row, s)); }
            }
            if (targets.Count == 0) { return 0; }
            using IDisposable edit = BeginEditScope();
            _applying = true;
            var newSel = new List<TrackItemRef>();
            foreach ((TrackRow row, TrackSection s) in targets)
            {
                row.Sections!.SetSectionRange(s.Id, s.Start, tick);
                uint id = row.Sections.AddSection(tick, s.End, s.Label, s.Payload);
                newSel.Add(new TrackItemRef(row, TrackItemKind.Section, s.Id));
                if (id != 0) { newSel.Add(new TrackItemRef(row, TrackItemKind.Section, id)); }
            }
            _applying = false;
            SelectMany(newSel);
            return targets.Count;
        }

        /// <summary>選択区間の開始(or 終端)を tick へ詰める(tick が内側にあるものだけ)。</summary>
        public int TrimSelectedSectionsTo(long tick, bool trimStart)
        {
            var targets = new List<(TrackRow Row, TrackSection S)>();
            foreach (TrackItemRef r in _selection)
            {
                if (r.Kind != TrackItemKind.Section || r.Row.Sections == null || r.Row.IsLocked) { continue; }
                if (r.Row.Sections.TryGetSection((uint)r.Id, out TrackSection s) && tick > s.Start && tick < s.End) { targets.Add((r.Row, s)); }
            }
            if (targets.Count == 0) { return 0; }
            using IDisposable edit = BeginEditScope();
            _applying = true;
            foreach ((TrackRow row, TrackSection s) in targets)
            {
                if (trimStart) { row.Sections!.SetSectionRange(s.Id, tick, s.End); } else { row.Sections!.SetSectionRange(s.Id, s.Start, tick); }
            }
            _applying = false;
            Invalidate();
            return targets.Count;
        }

        /// <summary>複数操作を 1 つの EditStarted/EditEnded に括る(入れ子は外側が閉じる)。</summary>
        public IDisposable BeginEditScope()
        {
            bool closes = !_editOpen;
            OpenEdit();
            return new EditScope(this, closes);
        }

        private sealed class EditScope : IDisposable
        {
            private readonly TrackAreaState _owner;
            private readonly bool _closes;
            public EditScope(TrackAreaState owner, bool closes) { _owner = owner; _closes = closes; }
            public void Dispose() { if (_closes) { _owner.CloseEdit(false); } }
        }

        // ---- クリップボード ----

        public TrackClipboard CopySelected()
        {
            var items = new List<TrackClipItem>();
            long origin = long.MaxValue;
            foreach (TrackItemRef r in _selection)
            {
                if (!TryGetItemRange(r, out long start, out long end)) { continue; }
                string? label = null;
                object? payload = null;
                if (r.Kind == TrackItemKind.Key && r.Row.Keys!.TryGetKey((uint)r.Id, out TrackKey k)) { label = k.Label; }
                if (r.Kind == TrackItemKind.Section && r.Row.Sections!.TryGetSection((uint)r.Id, out TrackSection s)) { label = s.Label; payload = s.Payload; }
                items.Add(new TrackClipItem(r.Row, r.Kind, start, end - start, label, payload));
                origin = Math.Min(origin, start);
            }
            if (items.Count == 0) { return new TrackClipboard(items, 0); }
            for (int i = 0; i < items.Count; i++) { items[i] = items[i] with { Tick = items[i].Tick - origin }; }
            items.Sort((a, b) => a.Tick.CompareTo(b.Tick));
            return new TrackClipboard(items, origin);
        }

        public TrackClipboard CutSelected()
        {
            TrackClipboard clip = CopySelected();
            DeleteSelected();
            return clip;
        }

        /// <summary>
        /// 元の行(ツリーに残っているもの)へ atTick 起点で貼る。<paramref name="targetRow"/> を与えると、
        /// クリップボードが 1 行分のときだけその行へ貼る。貼った項目を選択する。
        /// </summary>
        public int Paste(TrackClipboard clip, long atTick, TrackRow? targetRow = null)
        {
            if (clip.IsEmpty) { return 0; }
            bool singleRow = clip.Items.Select(i => i.Row).Distinct().Count() == 1;
            var added = new List<TrackItemRef>();
            using IDisposable edit = BeginEditScope();
            foreach (TrackClipItem item in clip.Items)
            {
                TrackRow row = targetRow != null && singleRow ? targetRow : item.Row;
                if (row.Tree != Rows || row.IsLocked) { continue; }
                long tick = atTick + item.Tick;
                TrackItemRef? r = item.Kind == TrackItemKind.Section
                    ? AddSection(row, tick, tick + item.Length, item.Label, item.Payload, select: false)
                    : AddKey(row, tick, item.Label, select: false);
                if (r.HasValue) { added.Add(r.Value); }
            }
            if (added.Count > 0) { SelectMany(added); }
            return added.Count;
        }

        // ---- 表示 ----

        /// <summary>全項目(無ければ内容区間)が収まるように時間軸を合わせる。</summary>
        public bool FrameAll()
        {
            long min = long.MaxValue, max = long.MinValue;
            foreach (TrackRow r in AllRows())
            {
                if (r.Keys != null)
                {
                    foreach (TrackKey k in r.Keys.Keys) { min = Math.Min(min, k.Tick); max = Math.Max(max, k.Tick); }
                }
                if (r.Sections != null)
                {
                    foreach (TrackSection s in r.Sections.Sections) { min = Math.Min(min, s.Start); max = Math.Max(max, s.End); }
                }
            }
            if (min == long.MaxValue) { return Time.FrameContent(0.05); }
            if (max == min) { max = min + 1; }
            Time.FrameRange(min, max, 0.1);
            return true;
        }

        public bool FrameSelection()
        {
            long min = long.MaxValue, max = long.MinValue;
            TrackRow? first = null;
            foreach (TrackItemRef r in _selection)
            {
                if (!TryGetItemRange(r, out long s, out long e)) { continue; }
                min = Math.Min(min, s);
                max = Math.Max(max, e);
                first ??= r.Row;
            }
            if (min == long.MaxValue) { return false; }
            if (max == min) { max = min + 1; }
            Time.FrameRange(min, max, 0.1);
            if (first != null) { EnsureRowVisible(first); }
            return true;
        }

        public void Invalidate() => Invalidated?.Invoke();

        // ---- 編集セッション ----

        private void OpenEdit()
        {
            if (_editOpen) { return; }
            _editOpen = true;
            EditStarted?.Invoke();
        }

        private void CloseEdit(bool cancelled)
        {
            if (!_editOpen) { return; }
            _editOpen = false;
            EditEnded?.Invoke(cancelled);
        }
    }
}
