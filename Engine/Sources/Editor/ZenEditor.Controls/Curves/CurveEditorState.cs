using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Controls.Curves
{
    /// <summary>編集対象のカーブ 1 本(表示名・色番号・表示可否)。</summary>
    public sealed class CurveEditorTrack
    {
        public CurveEditorTrack(ICurveModel model, string name, int colorIndex = 0)
        {
            Model = model;
            Name = name;
            ColorIndex = colorIndex;
        }

        public ICurveModel Model { get; }
        public string Name { get; }
        /// <summary>ビューのパレット番号(X/Y/Z… の色分け)。</summary>
        public int ColorIndex { get; }
        public bool IsVisible { get; set; } = true;
        /// <summary>false なら描くだけで選択・編集できない。</summary>
        public bool IsEditable { get; set; } = true;

        // 正規化表示のときの「表示値 = (値 - Offset) * Scale」。通常表示は Offset 0 / Scale 1。
        internal double DisplayOffset;
        internal double DisplayScale = 1;
    }

    /// <summary>キーの参照(カーブ番号 + 安定 Id)。</summary>
    public readonly record struct KeyRef(int Curve, uint KeyId);

    public enum CurveHitKind : byte
    {
        None,
        Key,
        InHandle,
        OutHandle,
        /// <summary>カーブ線の上(キーではない)。</summary>
        Curve,
    }

    public readonly record struct CurveHit(CurveHitKind Kind, KeyRef Key, int Curve)
    {
        public static readonly CurveHit None = new(CurveHitKind.None, default, -1);
        public bool IsNone => Kind == CurveHitKind.None;
    }

    /// <summary>入力の修飾キー(Avalonia 非依存)。</summary>
    [Flags]
    public enum EditModifiers : byte
    {
        None = 0,
        Shift = 1,
        Control = 2,
        Alt = 4,
    }

    public enum CurveGesture : byte
    {
        None,
        DragKeys,
        DragHandle,
        BoxSelect,
    }

    /// <summary>ドラッグ中の軸ロック(Shift で最初に大きく動いた軸だけに拘束)。</summary>
    public enum DragAxisLock : byte
    {
        None,
        Time,
        Value,
    }

    /// <summary>コピーしたキー(カーブ番号ごと・先頭キーからの相対 tick)。カーブ番号が無いトラックへは貼れない。</summary>
    public sealed class CurveClipboard
    {
        public CurveClipboard(IReadOnlyList<(int Curve, CurveKey Key)> keys, long originTick)
        {
            Keys = keys;
            OriginTick = originTick;
        }

        /// <summary>Key.Tick は元の絶対 tick。貼り付け時に (Tick - OriginTick) + 貼り付け先 で配置する。</summary>
        public IReadOnlyList<(int Curve, CurveKey Key)> Keys { get; }
        public long OriginTick { get; }
        public bool IsEmpty => Keys.Count == 0;
    }

    /// <summary>
    /// カーブエディタの編集状態(UI 非依存)。時間軸(<see cref="Time"/>)と値軸(<see cref="Values"/>)の写像、
    /// 選択集合、ジェスチャ(キー移動 / ハンドル編集 / 矩形選択)、キー・ハンドルのヒットテストを持つ。
    /// 描画とイベント配線はビュー(CurveEditorView)が行い、ここは「ピクセル座標 + 修飾キー」だけを受け取る。
    /// <list type="bullet">
    ///   <item>モデルへの書き込みは <see cref="ICurveModel"/> 経由のみ。</item>
    ///   <item>1 ジェスチャ(押下→離す)は <see cref="EditStarted"/>/<see cref="EditEnded"/> で括る。ホストはこの間の
    ///   モデル変更通知を 1 トランザクションにまとめる。Undo スタックはここには無い。</item>
    ///   <item><see cref="Cancel"/>(Esc)はジェスチャ開始時のスナップショットへ戻す(Control 内で閉じる取消)。</item>
    ///   <item>重み無しの側のハンドルは固定長。傾き(値/秒)と画面角度の相互変換は <see cref="HandleOffset"/>/<see cref="SlopeFromHandle"/>。
    ///   重み付きの側(<see cref="ICurveModel.SupportsWeightedTangents"/> のモデルだけ)はハンドルの水平長 = 重み(秒)で、
    ///   ドラッグで傾きと重みを同時に変える(<see cref="HandleOffsetOf"/>)。</item>
    ///   <item>正規化表示(<see cref="IsNormalized"/>)はカーブごとにキーの値域を [0,1] へ写す表示だけの変換。
    ///   モデルの値は変わらない。値域はジェスチャ中は固定(ドラッグで形が逃げない)。</item>
    /// </list>
    /// </summary>
    public sealed class CurveEditorState
    {
        private readonly List<CurveEditorTrack> _tracks = new();
        private readonly HashSet<KeyRef> _selection = new();
        private readonly Dictionary<KeyRef, CurveKey> _dragOrigin = new();
        private CurveGesture _gesture;
        private KeyRef _gestureKey;
        private CurveHitKind _gestureHandle;
        private double _downX, _downY;
        private double _boxX, _boxY;
        private bool _gestureMoved;
        private bool _gestureAdditive;
        private DragAxisLock _axisLock;
        private bool _editOpen;
        private bool _normalized;
        private bool _normRangesDirty = true;

        public CurveEditorState(TimeViewport time)
        {
            Time = time;
            Values = new ValueAxis();
            Values.Changed += () => Invalidated?.Invoke();
            Time.Changed += () => Invalidated?.Invoke();
        }

        public TimeViewport Time { get; }
        public ValueAxis Values { get; }
        public IReadOnlyList<CurveEditorTrack> Tracks => _tracks;

        /// <summary>キーのヒット半径(px)。</summary>
        public double KeyHitRadius { get; set; } = 6;
        /// <summary>ハンドル先端のヒット半径(px)。</summary>
        public double HandleHitRadius { get; set; } = 6;
        /// <summary>ハンドルの長さ(px、固定)。</summary>
        public double HandleLength { get; set; } = 40;
        /// <summary>カーブ線のヒット距離(px)。</summary>
        public double CurveHitDistance { get; set; } = 5;
        /// <summary>この距離(px)未満の移動はクリック扱い(ジェスチャ未開始)。</summary>
        public double DragThreshold { get; set; } = 3;

        /// <summary>値のスナップ刻み。null = スナップしない。ドラッグ・キー追加・ナッジで使う(数値入力には掛けない)。</summary>
        public double? ValueSnapStep { get; set; }

        /// <summary>正規化表示(カーブごとに値域を [0,1] へ)。切り替えると値軸は [−0.05, 1.05] に合わせる。</summary>
        public bool IsNormalized
        {
            get => _normalized;
            set
            {
                if (value == _normalized) { return; }
                _normalized = value;
                _normRangesDirty = true;
                if (value) { Values.FrameRange(0, 1, 0.05); }
                else { FrameAll(); }
                Invalidated?.Invoke();
            }
        }

        public CurveGesture Gesture => _gesture;
        public DragAxisLock AxisLock => _axisLock;
        public bool IsEditing => _editOpen;
        public IReadOnlyCollection<KeyRef> Selection => _selection;
        public bool HasSelection => _selection.Count > 0;

        /// <summary>矩形選択中の矩形(px: x0,y0,x1,y1)。無ければ null。</summary>
        public (double X0, double Y0, double X1, double Y1)? SelectionBox =>
            _gesture == CurveGesture.BoxSelect && _gestureMoved
                ? (Math.Min(_downX, _boxX), Math.Min(_downY, _boxY), Math.Max(_downX, _boxX), Math.Max(_downY, _boxY))
                : null;

        public event Action? Invalidated;
        public event Action? SelectionChanged;
        /// <summary>モデルを書き換えるジェスチャ/操作の開始。</summary>
        public event Action? EditStarted;
        /// <summary>終了。引数 = 取消されたか。</summary>
        public event Action<bool>? EditEnded;

        // ---- トラック ----

        public CurveEditorTrack AddTrack(ICurveModel model, string name, int colorIndex = 0)
        {
            var t = new CurveEditorTrack(model, name, colorIndex);
            _tracks.Add(t);
            model.Changed += OnModelChanged;
            _normRangesDirty = true;
            Invalidated?.Invoke();
            return t;
        }

        /// <summary>トラックの表示を切り替える(非表示にしたトラックのキーは選択から外す)。</summary>
        public void SetTrackVisible(int curve, bool visible)
        {
            if ((uint)curve >= (uint)_tracks.Count || _tracks[curve].IsVisible == visible) { return; }
            _tracks[curve].IsVisible = visible;
            if (!visible && _selection.RemoveWhere(r => r.Curve == curve) > 0) { SelectionChanged?.Invoke(); }
            Invalidated?.Invoke();
        }

        public void ClearTracks()
        {
            foreach (CurveEditorTrack t in _tracks) { t.Model.Changed -= OnModelChanged; }
            _tracks.Clear();
            if (_selection.Count > 0) { _selection.Clear(); SelectionChanged?.Invoke(); }
            Invalidated?.Invoke();
        }

        private void OnModelChanged(CurveChange change)
        {
            if (change.Kind == CurveChangeKind.KeyRemoved && change.Before is CurveKey removed)
            {
                int curve = IndexOfSelectedCurveMissingKey(removed.Id);
                if (curve >= 0 && _selection.Remove(new KeyRef(curve, removed.Id))) { SelectionChanged?.Invoke(); }
            }
            else if (change.Kind == CurveChangeKind.Reset)
            {
                int before = _selection.Count;
                _selection.RemoveWhere(r => !TryGetKey(r, out _));
                if (_selection.Count != before) { SelectionChanged?.Invoke(); }
            }
            // ジェスチャ中は正規化の値域を固定(ドラッグで形が逃げない)。終了時に再計算する。
            if (_gesture == CurveGesture.None && !_editOpen) { _normRangesDirty = true; }
            Invalidated?.Invoke();
        }

        // KeyRemoved 通知はどのモデルからかを含まないので、Id を持たないカーブを探して選択から外す。
        private int IndexOfSelectedCurveMissingKey(uint keyId)
        {
            foreach (KeyRef r in _selection)
            {
                if (r.KeyId == keyId && _tracks[r.Curve].Model.IndexOf(keyId) < 0) { return r.Curve; }
            }
            return -1;
        }

        // ---- 正規化 ----

        private void EnsureNormRanges()
        {
            if (!_normRangesDirty) { return; }
            _normRangesDirty = false;
            foreach (CurveEditorTrack t in _tracks)
            {
                if (!_normalized || t.Model.Keys.Count == 0)
                {
                    t.DisplayOffset = 0;
                    t.DisplayScale = 1;
                    continue;
                }
                double min = double.MaxValue, max = double.MinValue;
                foreach (CurveKey k in t.Model.Keys)
                {
                    if (k.Value < min) { min = k.Value; }
                    if (k.Value > max) { max = k.Value; }
                }
                if (max - min < 1e-9)
                {
                    // 平坦なカーブは中央(0.5)に置く。
                    t.DisplayOffset = min - 0.5;
                    t.DisplayScale = 1;
                }
                else
                {
                    t.DisplayOffset = min;
                    t.DisplayScale = 1.0 / (max - min);
                }
            }
        }

        /// <summary>モデル値 → 表示値(正規化表示でなければ恒等)。</summary>
        public double ToDisplay(int curve, double value)
        {
            EnsureNormRanges();
            CurveEditorTrack t = _tracks[curve];
            return (value - t.DisplayOffset) * t.DisplayScale;
        }

        /// <summary>表示値 → モデル値。</summary>
        public double FromDisplay(int curve, double display)
        {
            EnsureNormRanges();
            CurveEditorTrack t = _tracks[curve];
            return display / t.DisplayScale + t.DisplayOffset;
        }

        /// <summary>表示の値スケール(表示値/モデル値)。傾きの画面変換に使う。</summary>
        public double DisplayScaleOf(int curve)
        {
            EnsureNormRanges();
            return _tracks[curve].DisplayScale;
        }

        // ---- 写像 ----

        /// <summary>画面上の 1 秒あたりピクセル。</summary>
        public double PixelsPerSecond => Time.PixelsPerTick * Time.Rate.TicksPerSecond;

        public (double X, double Y) KeyToPixel(int curve, in CurveKey key) =>
            (Time.TickToPixel(key.Tick), Values.ValueToPixel(ToDisplay(curve, key.Value)));

        /// <summary>傾き(値/秒)→ 固定長ハンドルの画面オフセット(出側。入側は符号反転)。</summary>
        public (double Dx, double Dy) HandleOffset(int curve, float slope)
        {
            double sx = PixelsPerSecond;
            double sy = Values.PixelsPerValue * DisplayScaleOf(curve);
            double dx = 1, dy = -slope * sy / sx; // y は下向き
            double len = Math.Sqrt(dx * dx + dy * dy);
            if (!double.IsFinite(len) || len == 0) { return (HandleLength, 0); }
            return (dx / len * HandleLength, dy / len * HandleLength);
        }

        /// <summary>
        /// キーのハンドルの画面オフセット(出側。入側は呼び出し側が符号反転して使う)。重み付きの側は重み(秒)と傾きから
        /// 実寸で、重み無しの側は固定長(<see cref="HandleOffset"/>)で返す。重み付きの長さは隣の区間長で頭打ち(評価と同じ)。
        /// </summary>
        public (double Dx, double Dy) HandleOffsetOf(int curve, in CurveKey key, bool isIn)
        {
            float slope = isIn ? key.InSlope : key.OutSlope;
            bool weighted = isIn ? key.IsInWeighted : key.IsOutWeighted;
            if (!weighted || !_tracks[curve].Model.SupportsWeightedTangents) { return HandleOffset(curve, slope); }
            double seconds = Math.Clamp(isIn ? key.InWeight : key.OutWeight, 0, AdjacentSegmentSeconds(curve, key, isIn));
            double sy = Values.PixelsPerValue * DisplayScaleOf(curve);
            return (seconds * PixelsPerSecond, -slope * seconds * sy);
        }

        /// <summary>キーの入側(前の区間)/出側(次の区間)の長さ(秒)。隣が無ければ 0。</summary>
        public double AdjacentSegmentSeconds(int curve, in CurveKey key, bool isIn)
        {
            ICurveModel m = _tracks[curve].Model;
            int i = m.IndexOf(key.Id);
            if (i < 0) { return 0; }
            int j = isIn ? i - 1 : i + 1;
            if (j < 0 || j >= m.Keys.Count) { return 0; }
            return m.Rate.TicksToSeconds(Math.Abs(m.Keys[i].Tick - m.Keys[j].Tick));
        }

        /// <summary>ハンドル先端の画面位置 → 傾き(値/秒)。<paramref name="isIn"/> なら左向き。水平方向 0 は微小値にクランプ。</summary>
        public float SlopeFromHandle(int curve, double keyX, double keyY, double px, double py, bool isIn)
        {
            double dx = px - keyX;
            double dy = py - keyY;
            if (isIn) { dx = -dx; dy = -dy; }
            if (dx < 1e-3) { dx = 1e-3; }
            double slopePx = -dy / dx;
            return (float)(slopePx * PixelsPerSecond / (Values.PixelsPerValue * DisplayScaleOf(curve)));
        }

        private double SnapValue(double value)
        {
            if (ValueSnapStep is double step && step > 0)
            {
                return Math.Round(value / step) * step;
            }
            return value;
        }

        // ---- 選択 ----

        public bool IsSelected(KeyRef key) => _selection.Contains(key);

        public void ClearSelection()
        {
            if (_selection.Count == 0) { return; }
            _selection.Clear();
            SelectionChanged?.Invoke();
            Invalidated?.Invoke();
        }

        public void Select(KeyRef key, bool additive = false)
        {
            if (!additive) { _selection.Clear(); }
            _selection.Add(key);
            SelectionChanged?.Invoke();
            Invalidated?.Invoke();
        }

        public void SelectMany(IEnumerable<KeyRef> keys, bool additive = false)
        {
            if (!additive) { _selection.Clear(); }
            foreach (KeyRef k in keys) { _selection.Add(k); }
            SelectionChanged?.Invoke();
            Invalidated?.Invoke();
        }

        public void ToggleSelect(KeyRef key)
        {
            if (!_selection.Remove(key)) { _selection.Add(key); }
            SelectionChanged?.Invoke();
            Invalidated?.Invoke();
        }

        public void SelectAll()
        {
            _selection.Clear();
            for (int c = 0; c < _tracks.Count; c++)
            {
                CurveEditorTrack t = _tracks[c];
                if (!t.IsVisible || !t.IsEditable) { continue; }
                foreach (CurveKey k in t.Model.Keys) { _selection.Add(new KeyRef(c, k.Id)); }
            }
            SelectionChanged?.Invoke();
            Invalidated?.Invoke();
        }

        /// <summary>矩形(px)内のキーを選択。</summary>
        public void SelectInBox(double x0, double y0, double x1, double y1, bool additive)
        {
            if (!additive) { _selection.Clear(); }
            for (int c = 0; c < _tracks.Count; c++)
            {
                CurveEditorTrack t = _tracks[c];
                if (!t.IsVisible || !t.IsEditable) { continue; }
                foreach (CurveKey k in t.Model.Keys)
                {
                    (double x, double y) = KeyToPixel(c, k);
                    if (x >= x0 && x <= x1 && y >= y0 && y <= y1) { _selection.Add(new KeyRef(c, k.Id)); }
                }
            }
            SelectionChanged?.Invoke();
            Invalidated?.Invoke();
        }

        public bool TryGetKey(KeyRef r, out CurveKey key)
        {
            if (r.Curve < 0 || r.Curve >= _tracks.Count) { key = default; return false; }
            return _tracks[r.Curve].Model.TryGetKey(r.KeyId, out key);
        }

        public IEnumerable<(KeyRef Ref, CurveKey Key)> SelectedKeys()
        {
            foreach (KeyRef r in _selection)
            {
                if (TryGetKey(r, out CurveKey k)) { yield return (r, k); }
            }
        }

        // ---- ヒットテスト ----

        /// <summary>ハンドルの表示対象か(選択中かつ、その側の区間が Cubic)。</summary>
        public bool ShowsHandles(int curve, in CurveKey key, out bool showIn, out bool showOut)
        {
            showIn = showOut = false;
            if (!_selection.Contains(new KeyRef(curve, key.Id))) { return false; }
            ICurveModel m = _tracks[curve].Model;
            int i = m.IndexOf(key.Id);
            if (i < 0) { return false; }
            showOut = key.Interpolation == CurveInterpolation.Cubic && i + 1 < m.Keys.Count;
            showIn = i > 0 && m.Keys[i - 1].Interpolation == CurveInterpolation.Cubic;
            return showIn || showOut;
        }

        /// <summary>ヒット優先順: ハンドル(選択キー) → キー → カーブ線。</summary>
        public CurveHit HitTest(double x, double y)
        {
            // ハンドル
            foreach (KeyRef r in _selection)
            {
                if (!TryGetKey(r, out CurveKey k) || !_tracks[r.Curve].IsVisible || !_tracks[r.Curve].IsEditable) { continue; }
                if (!ShowsHandles(r.Curve, k, out bool showIn, out bool showOut)) { continue; }
                (double kx, double ky) = KeyToPixel(r.Curve, k);
                if (showOut)
                {
                    (double dx, double dy) = HandleOffsetOf(r.Curve, k, isIn: false);
                    if (Dist(x, y, kx + dx, ky + dy) <= HandleHitRadius) { return new CurveHit(CurveHitKind.OutHandle, r, r.Curve); }
                }
                if (showIn)
                {
                    (double dx, double dy) = HandleOffsetOf(r.Curve, k, isIn: true);
                    if (Dist(x, y, kx - dx, ky - dy) <= HandleHitRadius) { return new CurveHit(CurveHitKind.InHandle, r, r.Curve); }
                }
            }
            // キー(後ろのトラックが手前)
            double best = double.MaxValue;
            CurveHit bestHit = CurveHit.None;
            for (int c = _tracks.Count - 1; c >= 0; c--)
            {
                CurveEditorTrack t = _tracks[c];
                if (!t.IsVisible || !t.IsEditable) { continue; }
                foreach (CurveKey k in t.Model.Keys)
                {
                    (double kx, double ky) = KeyToPixel(c, k);
                    double d = Dist(x, y, kx, ky);
                    if (d <= KeyHitRadius && d < best)
                    {
                        best = d;
                        bestHit = new CurveHit(CurveHitKind.Key, new KeyRef(c, k.Id), c);
                    }
                }
            }
            if (!bestHit.IsNone) { return bestHit; }
            // カーブ線
            double tick = Time.PixelToTick(x);
            for (int c = _tracks.Count - 1; c >= 0; c--)
            {
                CurveEditorTrack t = _tracks[c];
                if (!t.IsVisible || !t.IsEditable || t.Model.Keys.Count == 0) { continue; }
                double cy = Values.ValueToPixel(ToDisplay(c, t.Model.Evaluate(tick)));
                if (Math.Abs(cy - y) <= CurveHitDistance) { return new CurveHit(CurveHitKind.Curve, default, c); }
            }
            return CurveHit.None;
        }

        private static double Dist(double x0, double y0, double x1, double y1)
        {
            double dx = x1 - x0, dy = y1 - y0;
            return Math.Sqrt(dx * dx + dy * dy);
        }

        // ---- ジェスチャ ----

        /// <summary>左ボタン押下。戻り値 = 何かに当たった(ビューはポインタをキャプチャする)。</summary>
        public bool PointerDown(double x, double y, EditModifiers mods)
        {
            if (_gesture != CurveGesture.None) { Cancel(); }
            EnsureNormRanges();
            _downX = _boxX = x;
            _downY = _boxY = y;
            _gestureMoved = false;
            _axisLock = DragAxisLock.None;
            _gestureAdditive = (mods & EditModifiers.Shift) != 0;
            CurveHit hit = HitTest(x, y);
            switch (hit.Kind)
            {
                case CurveHitKind.InHandle:
                case CurveHitKind.OutHandle:
                    _gesture = CurveGesture.DragHandle;
                    _gestureKey = hit.Key;
                    _gestureHandle = hit.Kind;
                    SnapshotSelection();
                    return true;
                case CurveHitKind.Key:
                    if (_gestureAdditive)
                    {
                        ToggleSelect(hit.Key);
                        if (!_selection.Contains(hit.Key)) { return true; } // 外しただけ: ドラッグしない
                    }
                    else if (!_selection.Contains(hit.Key))
                    {
                        Select(hit.Key);
                    }
                    _gesture = CurveGesture.DragKeys;
                    _gestureKey = hit.Key;
                    SnapshotSelection();
                    return true;
                default:
                    _gesture = CurveGesture.BoxSelect;
                    return true;
            }
        }

        public void PointerMove(double x, double y) => PointerMove(x, y, EditModifiers.None);

        /// <summary>移動。Shift を押していると、最初に大きく動いた軸だけに拘束する(軸ロック)。離すと解除。</summary>
        public void PointerMove(double x, double y, EditModifiers mods)
        {
            if (_gesture == CurveGesture.None) { return; }
            if (!_gestureMoved)
            {
                if (Dist(x, y, _downX, _downY) < DragThreshold) { return; }
                _gestureMoved = true;
                if (_gesture != CurveGesture.BoxSelect) { OpenEdit(); }
            }
            if (_gesture == CurveGesture.DragKeys)
            {
                bool shift = (mods & EditModifiers.Shift) != 0;
                if (!shift)
                {
                    _axisLock = DragAxisLock.None;
                }
                else if (_axisLock == DragAxisLock.None)
                {
                    _axisLock = Math.Abs(x - _downX) >= Math.Abs(y - _downY) ? DragAxisLock.Time : DragAxisLock.Value;
                }
            }
            switch (_gesture)
            {
                case CurveGesture.DragKeys:
                    ApplyKeyDrag(x, y);
                    break;
                case CurveGesture.DragHandle:
                    ApplyHandleDrag(x, y);
                    break;
                case CurveGesture.BoxSelect:
                    _boxX = x;
                    _boxY = y;
                    Invalidated?.Invoke();
                    break;
            }
        }

        public void PointerUp(double x, double y)
        {
            if (_gesture == CurveGesture.None) { return; }
            CurveGesture g = _gesture;
            bool moved = _gestureMoved;
            _gesture = CurveGesture.None;
            _axisLock = DragAxisLock.None;
            _dragOrigin.Clear();
            if (g == CurveGesture.BoxSelect)
            {
                if (moved)
                {
                    SelectInBox(Math.Min(_downX, x), Math.Min(_downY, y), Math.Max(_downX, x), Math.Max(_downY, y), _gestureAdditive);
                }
                else if (!_gestureAdditive)
                {
                    ClearSelection();
                }
                Invalidated?.Invoke();
                return;
            }
            if (moved) { CloseEdit(cancelled: false); }
            _normRangesDirty = true;
            Invalidated?.Invoke();
        }

        /// <summary>ジェスチャ取消(Esc / キャプチャ喪失)。キー/ハンドルは開始時の状態へ戻す。</summary>
        public void Cancel()
        {
            if (_gesture == CurveGesture.None) { return; }
            CurveGesture g = _gesture;
            bool moved = _gestureMoved;
            _gesture = CurveGesture.None;
            _axisLock = DragAxisLock.None;
            if (g != CurveGesture.BoxSelect && moved)
            {
                foreach ((KeyRef r, CurveKey orig) in _dragOrigin)
                {
                    _tracks[r.Curve].Model.SetKey(orig);
                }
                CloseEdit(cancelled: true);
            }
            _dragOrigin.Clear();
            _normRangesDirty = true;
            Invalidated?.Invoke();
        }

        private void SnapshotSelection()
        {
            _dragOrigin.Clear();
            foreach ((KeyRef r, CurveKey k) in SelectedKeys()) { _dragOrigin[r] = k; }
            if (!_dragOrigin.ContainsKey(_gestureKey) && TryGetKey(_gestureKey, out CurveKey gk)) { _dragOrigin[_gestureKey] = gk; }
        }

        private void ApplyKeyDrag(double x, double y)
        {
            double dTick = Time.Snap(Time.PixelToTick(x) - Time.PixelToTick(_downX));
            long dt = (long)Math.Round(dTick);
            double dvDisplay = Values.PixelToValue(y) - Values.PixelToValue(_downY);
            if (_axisLock == DragAxisLock.Time) { dvDisplay = 0; }
            if (_axisLock == DragAxisLock.Value) { dt = 0; }

            // 未選択キーと衝突する移動は tick を据え置く(ドラッグ中に他のキーを消さない)。
            bool collides = false;
            foreach ((KeyRef r, CurveKey orig) in _dragOrigin)
            {
                long target = orig.Tick + dt;
                ICurveModel m = _tracks[r.Curve].Model;
                foreach (CurveKey other in m.Keys)
                {
                    if (other.Tick == target && other.Id != orig.Id && !_dragOrigin.ContainsKey(new KeyRef(r.Curve, other.Id)))
                    {
                        collides = true;
                        break;
                    }
                }
                if (collides) { break; }
            }
            if (collides)
            {
                // 現在の tick を保ったまま値だけ更新する。
                foreach ((KeyRef r, CurveKey orig) in _dragOrigin)
                {
                    if (TryGetKey(r, out CurveKey cur))
                    {
                        _tracks[r.Curve].Model.SetKey(cur.WithValue((float)DraggedValue(r.Curve, orig.Value, dvDisplay)));
                    }
                }
                return;
            }
            // 移動方向に応じた順で適用(選択同士の一時衝突を避ける)。
            IEnumerable<KeyValuePair<KeyRef, CurveKey>> ordered = dt >= 0
                ? _dragOrigin.OrderByDescending(p => p.Value.Tick)
                : _dragOrigin.OrderBy(p => p.Value.Tick);
            foreach ((KeyRef r, CurveKey orig) in ordered)
            {
                _tracks[r.Curve].Model.SetKey(orig with { Tick = orig.Tick + dt, Value = (float)DraggedValue(r.Curve, orig.Value, dvDisplay) });
            }
        }

        // 表示値の変位 → そのカーブのモデル値(正規化のスケールを戻し、値スナップを掛ける)。
        private double DraggedValue(int curve, float origValue, double dvDisplay)
        {
            double dv = dvDisplay / DisplayScaleOf(curve);
            return SnapValue(origValue + dv);
        }

        private void ApplyHandleDrag(double x, double y)
        {
            if (!_dragOrigin.TryGetValue(_gestureKey, out CurveKey orig) || !TryGetKey(_gestureKey, out CurveKey cur)) { return; }
            int curve = _gestureKey.Curve;
            (double kx, double ky) = KeyToPixel(curve, cur);
            bool isIn = _gestureHandle == CurveHitKind.InHandle;
            float slope = SlopeFromHandle(curve, kx, ky, x, y, isIn);
            TangentMode mode = orig.TangentMode switch
            {
                TangentMode.Broken => TangentMode.Broken,
                _ => TangentMode.User, // Auto 系/User はユーザー指定(入出連動)へ
            };
            CurveKey next = mode == TangentMode.Broken
                ? (isIn ? cur with { TangentMode = mode, InSlope = slope } : cur with { TangentMode = mode, OutSlope = slope })
                : cur with { TangentMode = mode, InSlope = slope, OutSlope = slope };
            // 重み付きの側はハンドルの水平長 = 重み(秒)。連動モードでも重みはつまんだ側だけ変える。
            if (_tracks[curve].Model.SupportsWeightedTangents && (isIn ? cur.IsInWeighted : cur.IsOutWeighted))
            {
                double dxPx = isIn ? kx - x : x - kx;
                float weight = (float)Math.Clamp(dxPx / PixelsPerSecond, 0, AdjacentSegmentSeconds(curve, cur, isIn));
                next = isIn ? next with { InWeight = weight } : next with { OutWeight = weight };
            }
            _tracks[curve].Model.SetKey(next);
        }

        // ---- 非ジェスチャ操作(キーバインドはホストが行う) ----

        public int DeleteSelected()
        {
            if (_selection.Count == 0) { return 0; }
            List<KeyRef> targets = _selection.ToList();
            OpenEdit();
            int n = 0;
            foreach (KeyRef r in targets)
            {
                if (_tracks[r.Curve].Model.RemoveKey(r.KeyId)) { n++; }
            }
            _selection.Clear();
            CloseEdit(false);
            SelectionChanged?.Invoke();
            Invalidated?.Invoke();
            return n;
        }

        public void SetInterpolationOfSelected(CurveInterpolation interpolation)
        {
            if (_selection.Count == 0) { return; }
            OpenEdit();
            foreach ((KeyRef r, CurveKey k) in SelectedKeys().ToList())
            {
                _tracks[r.Curve].Model.SetKey(k with { Interpolation = interpolation });
            }
            CloseEdit(false);
        }

        /// <summary>
        /// 外部の編集子(数値入力欄など)が 1 ジェスチャを括るためのスコープ。既に開いていれば何もしない
        /// (入れ子は外側が閉じる)。Dispose で <see cref="EditEnded"/>(取消なし)。
        /// </summary>
        public IDisposable BeginEditScope()
        {
            bool opened = !_editOpen;
            if (opened) { OpenEdit(); }
            return new EditScope(this, opened);
        }

        private sealed class EditScope : IDisposable
        {
            private CurveEditorState? _owner;
            private readonly bool _closes;
            public EditScope(CurveEditorState owner, bool closes) { _owner = owner; _closes = closes; }
            public void Dispose()
            {
                CurveEditorState? o = _owner;
                _owner = null;
                if (o != null && _closes) { o.CloseEdit(false); }
            }
        }

        /// <summary>選択キーの時刻を絶対値で設定(単一選択専用。複数選択では false)。移動先の衝突は SetKey の置換規則。</summary>
        public bool SetSelectedTime(long tick)
        {
            if (_selection.Count != 1) { return false; }
            (KeyRef r, CurveKey k) = SelectedKeys().FirstOrDefault();
            if (k.Id == 0 || k.Tick == tick) { return k.Id != 0; }
            using (BeginEditScope())
            {
                _tracks[r.Curve].Model.SetKey(k.WithTick(tick));
            }
            return true;
        }

        /// <summary>選択キー全部の値を設定。</summary>
        public void SetSelectedValue(double value)
        {
            if (_selection.Count == 0) { return; }
            using (BeginEditScope())
            {
                foreach ((KeyRef r, CurveKey k) in SelectedKeys().ToList())
                {
                    if (k.Value != (float)value) { _tracks[r.Curve].Model.SetKey(k.WithValue((float)value)); }
                }
            }
        }

        /// <summary>
        /// 選択キーの入側/出側の傾き(値/秒)を設定。Auto 系は User(入出連動)へ切り替わり両側が同じ値になる。
        /// Broken は指定側だけ変わる。
        /// </summary>
        public void SetSelectedSlope(bool inSide, double slope)
        {
            if (_selection.Count == 0) { return; }
            float f = (float)slope;
            using (BeginEditScope())
            {
                foreach ((KeyRef r, CurveKey k) in SelectedKeys().ToList())
                {
                    CurveKey next = k.TangentMode == TangentMode.Broken
                        ? (inSide ? k with { InSlope = f } : k with { OutSlope = f })
                        : k with { TangentMode = TangentMode.User, InSlope = f, OutSlope = f };
                    if (next != k) { _tracks[r.Curve].Model.SetKey(next); }
                }
            }
        }

        /// <summary>
        /// 選択の共通値(数値入力欄の表示用)。全キーで同じなら値、違えば null。選択が無ければ全部 null。
        /// </summary>
        public (long? Tick, double? Value, double? InSlope, double? OutSlope, TangentMode? Mode) SelectedCommonValues()
        {
            long? tick = null; double? value = null, tin = null, tout = null; TangentMode? mode = null;
            bool first = true;
            bool tickSame = true, valueSame = true, inSame = true, outSame = true, modeSame = true;
            foreach ((_, CurveKey k) in SelectedKeys())
            {
                if (first)
                {
                    tick = k.Tick; value = k.Value; tin = k.InSlope; tout = k.OutSlope; mode = k.TangentMode;
                    first = false;
                    continue;
                }
                tickSame &= tick == k.Tick;
                valueSame &= value == k.Value;
                inSame &= tin == k.InSlope;
                outSame &= tout == k.OutSlope;
                modeSame &= mode == k.TangentMode;
            }
            return (tickSame ? tick : null, valueSame ? value : null, inSame ? tin : null, outSame ? tout : null, modeSame ? mode : null);
        }

        public void SetTangentModeOfSelected(TangentMode mode)
        {
            if (_selection.Count == 0) { return; }
            OpenEdit();
            foreach ((KeyRef r, CurveKey k) in SelectedKeys().ToList())
            {
                _tracks[r.Curve].Model.SetKey(k with { TangentMode = mode });
            }
            CloseEdit(false);
        }

        /// <summary>選択キーのうち重み付きタンジェントを持てるトラックのものがあるか(UI の出し分け)。</summary>
        public bool CanWeightSelected => SelectedKeys().Any(p => _tracks[p.Ref.Curve].Model.SupportsWeightedTangents);

        /// <summary>選択キー(重みを持てるもの)の重み付き状態: 全部 true / 全部 false / 混在 null。</summary>
        public bool? SelectedWeightedState
        {
            get
            {
                bool? state = null;
                bool any = false;
                foreach ((KeyRef r, CurveKey k) in SelectedKeys())
                {
                    if (!_tracks[r.Curve].Model.SupportsWeightedTangents) { continue; }
                    bool w = k.Weights != TangentWeight.None;
                    if (!any) { state = w; any = true; }
                    else if (state != w) { return null; }
                }
                return state;
            }
        }

        /// <summary>
        /// 選択キーの重み付きタンジェントを入れる / 外す(1 編集)。入れるとき、まだ重みを持っていない側は隣の区間長の 1/3
        /// (= 重み無しと同じ形)で初期化するので、切り替えただけでは曲線が変わらない。重みを持てないトラックは無視する。
        /// </summary>
        public void SetWeightedOfSelected(bool weighted)
        {
            if (_selection.Count == 0) { return; }
            OpenEdit();
            foreach ((KeyRef r, CurveKey k) in SelectedKeys().ToList())
            {
                if (!_tracks[r.Curve].Model.SupportsWeightedTangents) { continue; }
                CurveKey next = k;
                if (weighted)
                {
                    if (!k.IsInWeighted) { next = next with { InWeight = (float)(AdjacentSegmentSeconds(r.Curve, k, isIn: true) / 3) }; }
                    if (!k.IsOutWeighted) { next = next with { OutWeight = (float)(AdjacentSegmentSeconds(r.Curve, k, isIn: false) / 3) }; }
                    next = next with { Weights = TangentWeight.Both };
                }
                else
                {
                    next = next with { Weights = TangentWeight.None };
                }
                _tracks[r.Curve].Model.SetKey(next);
            }
            CloseEdit(false);
        }

        /// <summary>選択キーを tick/値で相対移動(キーボードのナッジ)。値は <see cref="ValueSnapStep"/> に掛ける。</summary>
        public void NudgeSelected(long deltaTicks, double deltaValue)
        {
            if (_selection.Count == 0) { return; }
            OpenEdit();
            IEnumerable<(KeyRef Ref, CurveKey Key)> ordered = deltaTicks >= 0
                ? SelectedKeys().OrderByDescending(p => p.Key.Tick).ToList()
                : SelectedKeys().OrderBy(p => p.Key.Tick).ToList();
            foreach ((KeyRef r, CurveKey k) in ordered)
            {
                _tracks[r.Curve].Model.SetKey(k with { Tick = k.Tick + deltaTicks, Value = (float)SnapValue(k.Value + deltaValue) });
            }
            CloseEdit(false);
        }

        /// <summary>
        /// 選択キーを時間/値方向にスケール(ピボット基準)。tick は丸める。
        /// 縮小で複数キーが同 tick に潰れた場合は後勝ち(置換)。適用順はピボットからの距離順(縮小は近い順、拡大は遠い順)で
        /// 選択同士の一時衝突を避ける。
        /// </summary>
        public void ScaleSelected(double timeFactor, double valueFactor, long pivotTick, double pivotValue)
        {
            if (_selection.Count == 0) { return; }
            if (!double.IsFinite(timeFactor) || !double.IsFinite(valueFactor) || timeFactor <= 0) { return; }
            List<(KeyRef Ref, CurveKey Key)> keys = SelectedKeys().ToList();
            keys.Sort((a, b) =>
            {
                long da = Math.Abs(a.Key.Tick - pivotTick), db = Math.Abs(b.Key.Tick - pivotTick);
                return timeFactor < 1 ? da.CompareTo(db) : db.CompareTo(da);
            });
            OpenEdit();
            foreach ((KeyRef r, CurveKey k) in keys)
            {
                long tick = pivotTick + (long)Math.Round((k.Tick - pivotTick) * timeFactor);
                double value = pivotValue + (k.Value - pivotValue) * valueFactor;
                CurveKey next = k with { Tick = tick, Value = (float)value, InSlope = (float)(k.InSlope * valueFactor / timeFactor), OutSlope = (float)(k.OutSlope * valueFactor / timeFactor) };
                if (next != k) { _tracks[r.Curve].Model.SetKey(next); }
            }
            CloseEdit(false);
            _normRangesDirty = true;
            Invalidated?.Invoke();
        }

        /// <summary>カーブ上へキーを追加して選択する(ダブルクリック)。値はその時刻のカーブ値。</summary>
        public KeyRef? AddKeyOnCurve(int curve, double x)
        {
            if (curve < 0 || curve >= _tracks.Count || !_tracks[curve].IsEditable) { return null; }
            ICurveModel m = _tracks[curve].Model;
            long tick = Time.PixelToTickSnapped(x);
            float value = m.Evaluate(tick);
            OpenEdit();
            uint id = m.AddKey(tick, value);
            CloseEdit(false);
            var r = new KeyRef(curve, id);
            Select(r);
            return r;
        }

        /// <summary>任意位置へキーを追加して選択する。</summary>
        public KeyRef? AddKeyAt(int curve, double x, double y)
        {
            if (curve < 0 || curve >= _tracks.Count || !_tracks[curve].IsEditable) { return null; }
            ICurveModel m = _tracks[curve].Model;
            double value = SnapValue(FromDisplay(curve, Values.PixelToValue(y)));
            OpenEdit();
            uint id = m.AddKey(Time.PixelToTickSnapped(x), (float)value);
            CloseEdit(false);
            var r = new KeyRef(curve, id);
            Select(r);
            return r;
        }

        /// <summary>
        /// 指定 tick に「現在のカーブ値」でキーを打つ(再生ヘッド位置へのキー挿入)。対象 = 選択キーのあるカーブ、
        /// 選択が無ければ表示中の編集可能な全カーブ。打ったキーを選択する。戻り値 = 打った数。
        /// </summary>
        public int InsertKeysAtTick(long tick)
        {
            var targets = new SortedSet<int>();
            foreach (KeyRef r in _selection) { targets.Add(r.Curve); }
            if (targets.Count == 0)
            {
                for (int c = 0; c < _tracks.Count; c++)
                {
                    if (_tracks[c].IsVisible && _tracks[c].IsEditable) { targets.Add(c); }
                }
            }
            if (targets.Count == 0) { return 0; }
            var added = new List<KeyRef>();
            OpenEdit();
            foreach (int c in targets)
            {
                ICurveModel m = _tracks[c].Model;
                float value = m.Keys.Count > 0 ? m.Evaluate(tick) : 0;
                added.Add(new KeyRef(c, m.AddKey(tick, value)));
            }
            CloseEdit(false);
            SelectMany(added);
            return added.Count;
        }

        // ---- コピー / ペースト ----

        /// <summary>選択キーをコピー(モデルは変えない)。空選択なら空のクリップボード。</summary>
        public CurveClipboard CopySelected()
        {
            var list = new List<(int, CurveKey)>();
            long origin = long.MaxValue;
            foreach ((KeyRef r, CurveKey k) in SelectedKeys())
            {
                list.Add((r.Curve, k));
                if (k.Tick < origin) { origin = k.Tick; }
            }
            list.Sort((a, b) => a.Item2.Tick.CompareTo(b.Item2.Tick));
            return new CurveClipboard(list, list.Count == 0 ? 0 : origin);
        }

        /// <summary>コピーして削除。</summary>
        public CurveClipboard CutSelected()
        {
            CurveClipboard clip = CopySelected();
            DeleteSelected();
            return clip;
        }

        /// <summary>
        /// 貼り付け。先頭キーが <paramref name="atTick"/> に来るよう相対配置し、同カーブ番号のトラックへ入れる
        /// (無いカーブ番号は捨てる)。同 tick の既存キーは置換。貼ったキーを選択する。戻り値 = 貼った数。
        /// </summary>
        public int Paste(CurveClipboard clip, long atTick)
        {
            if (clip.IsEmpty) { return 0; }
            var added = new List<KeyRef>();
            OpenEdit();
            foreach ((int curve, CurveKey k) in clip.Keys)
            {
                if (curve < 0 || curve >= _tracks.Count || !_tracks[curve].IsEditable) { continue; }
                ICurveModel m = _tracks[curve].Model;
                long tick = atTick + (k.Tick - clip.OriginTick);
                uint id = m.AddKey(tick, k.Value, k.Interpolation, k.TangentMode);
                if (!k.HasAutoTangents)
                {
                    m.TryGetKey(id, out CurveKey placed);
                    m.SetKey(placed.WithSlopes(k.InSlope, k.OutSlope));
                }
                added.Add(new KeyRef(curve, id));
            }
            CloseEdit(false);
            SelectMany(added);
            return added.Count;
        }

        // ---- フレーミング ----

        /// <summary>全カーブの全キーが収まるよう両軸を合わせる。キーが無ければ false。</summary>
        public bool FrameAll()
        {
            var all = new List<(int Curve, CurveKey Key)>();
            for (int c = 0; c < _tracks.Count; c++)
            {
                if (!_tracks[c].IsVisible) { continue; }
                foreach (CurveKey k in _tracks[c].Model.Keys) { all.Add((c, k)); }
            }
            return FrameKeys(all);
        }

        public bool FrameSelection()
        {
            if (_selection.Count == 0) { return FrameAll(); }
            return FrameKeys(SelectedKeys().Select(p => (p.Ref.Curve, p.Key)));
        }

        private bool FrameKeys(IEnumerable<(int Curve, CurveKey Key)> keys)
        {
            long tMin = long.MaxValue, tMax = long.MinValue;
            double vMin = double.MaxValue, vMax = double.MinValue;
            bool any = false;
            foreach ((int c, CurveKey k) in keys)
            {
                any = true;
                double v = ToDisplay(c, k.Value);
                if (k.Tick < tMin) { tMin = k.Tick; }
                if (k.Tick > tMax) { tMax = k.Tick; }
                if (v < vMin) { vMin = v; }
                if (v > vMax) { vMax = v; }
            }
            if (!any) { return false; }
            Time.FrameRange(tMin, tMax, 0.1);
            Values.FrameRange(vMin, vMax, 0.1);
            return true;
        }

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
