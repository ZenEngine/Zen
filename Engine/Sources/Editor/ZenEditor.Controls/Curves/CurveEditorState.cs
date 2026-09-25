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
        /// <summary>変形ボックスのつまみ(<see cref="CurveHit.Box"/> がどれか)。</summary>
        TransformHandle,
    }

    /// <summary>変形ボックスのつまみ(辺の中点 4 + 角 4)。辺は 1 軸、角は 2 軸を拡縮する。</summary>
    public enum TransformBoxHandle : byte
    {
        None,
        Left,
        Right,
        Top,
        Bottom,
        TopLeft,
        TopRight,
        BottomLeft,
        BottomRight,
    }

    /// <summary>数値 Retime の基点。</summary>
    public enum RetimePivot : byte
    {
        /// <summary>選択の最初のキー。</summary>
        First,
        /// <summary>選択の最後のキー。</summary>
        Last,
        /// <summary>再生ヘッド(<see cref="CurveEditorState.PlayheadTick"/>。未設定なら最初のキー)。</summary>
        Playhead,
    }

    /// <summary>値の整列先。</summary>
    public enum ValueAlignMode : byte
    {
        Min,
        Max,
        Average,
    }

    /// <summary>時刻の整列先。</summary>
    public enum TimeAlignMode : byte
    {
        Earliest,
        Latest,
    }

    public readonly record struct CurveHit(CurveHitKind Kind, KeyRef Key, int Curve, TransformBoxHandle Box = TransformBoxHandle.None)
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
        /// <summary>変形ボックスのつまみで選択キーを拡縮(時間方向 = Retime)。</summary>
        ScaleBox,
    }

    /// <summary>ドラッグ中の軸ロック(Shift で最初に大きく動いた軸だけに拘束)。</summary>
    public enum DragAxisLock : byte
    {
        None,
        Time,
        Value,
    }

    /// <summary>
    /// コピーしたキー(カーブ番号ごと・先頭キーからの相対時刻)。キーは**形をそのまま**持つ(補間・接線モード・傾き・重み)。
    /// 時刻は <see cref="Rate"/> の tick で持ち、貼り付け先のレートへ秒で換算する(1000 tick/秒の資産から 30 tick/秒の
    /// シーケンスへ貼っても間隔が変わらない)。傾き(値/秒)と重み(秒)はレートに依らないので換算しない。
    /// </summary>
    public sealed class CurveClipboard
    {
        public CurveClipboard(IReadOnlyList<(int Curve, CurveKey Key)> keys, long originTick, TimeRate rate)
        {
            Keys = keys;
            OriginTick = originTick;
            Rate = rate;
        }

        /// <summary>Key.Tick は元の絶対 tick(<see cref="Rate"/>)。貼り付け時に (Tick - OriginTick) を秒で換算して貼り付け先へ置く。</summary>
        public IReadOnlyList<(int Curve, CurveKey Key)> Keys { get; }
        public long OriginTick { get; }
        /// <summary><see cref="Keys"/> と <see cref="OriginTick"/> の tick のレート。</summary>
        public TimeRate Rate { get; }
        public bool IsEmpty => Keys.Count == 0;

        /// <summary>コピー元が 1 本のカーブだけか(なら選択中の別カーブへ貼れる)。</summary>
        public bool IsSingleCurve => Keys.Count > 0 && Keys.All(k => k.Curve == Keys[0].Curve);

        /// <summary>先頭キーからの相対 tick を貼り付け先のレートへ(同じレートなら整数のまま)。</summary>
        public long OffsetIn(long tick, TimeRate target) =>
            target == Rate ? tick - OriginTick : target.SecondsToTickRounded(Rate.TicksToSeconds(tick - OriginTick));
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
        private KeyRef? _primary;
        // 変形ボックスのジェスチャ: 開始時のボックス(tick / 表示値)とつまみ。
        private TransformBoxHandle _boxHandle;
        private long _scaleT0, _scaleT1;
        private double _scaleV0, _scaleV1;
        private double _lastTimeFactor = 1;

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

        /// <summary>ハンドルドラッグで付けられる画面上の最大角度(度)。90° ちょうどは傾き無限大になるので手前で止める。</summary>
        public double MaxHandleAngleDegrees { get; set; } = 89;
        /// <summary>カーブ線のヒット距離(px)。</summary>
        public double CurveHitDistance { get; set; } = 5;
        /// <summary>この距離(px)未満の移動はクリック扱い(ジェスチャ未開始)。</summary>
        public double DragThreshold { get; set; } = 3;

        /// <summary>値のスナップ刻み。null = スナップしない。ドラッグ・キー追加・ナッジで使う(数値入力には掛けない)。</summary>
        public double? ValueSnapStep { get; set; }

        /// <summary>キードラッグの時刻を、他のキー(未選択・表示中のカーブ)と再生ヘッドへ吸着させるか。</summary>
        public bool SnapToKeys { get; set; }

        /// <summary><see cref="SnapToKeys"/> の吸着距離(px)。</summary>
        public double KeySnapDistance { get; set; } = 8;

        /// <summary>再生ヘッドの tick(ビューが渡す。吸着と Retime の基点に使う)。null = 無し。</summary>
        public long? PlayheadTick { get; set; }

        /// <summary>2 キー以上の選択に変形ボックス(拡縮つまみ)を出すか。</summary>
        public bool ShowTransformBox
        {
            get => _showTransformBox;
            set { if (value != _showTransformBox) { _showTransformBox = value; Invalidated?.Invoke(); } }
        }
        private bool _showTransformBox = true;

        /// <summary>変形ボックスのつまみの大きさ(px)と、キーからボックス枠までの余白(px)。</summary>
        public double TransformHandleSize { get; set; } = 7;
        public double TransformBoxPadding { get; set; } = 8;

        /// <summary>主キー(最後にクリック/選択したキー)。接線の一致操作の写し元。選択から外れたら null。</summary>
        public KeyRef? PrimaryKey => _primary is KeyRef p && _selection.Contains(p) ? p : null;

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

        /// <summary>
        /// ハンドル先端の画面位置 → 傾き(値/秒)。<paramref name="isIn"/> なら左向き。画面上の角度を
        /// ±<see cref="MaxHandleAngleDegrees"/> で頭打ちにする(真上/キーの後ろへ引いても傾きが天井知らずにならない)。
        /// </summary>
        public float SlopeFromHandle(int curve, double keyX, double keyY, double px, double py, bool isIn)
        {
            double dx = px - keyX;
            double dy = py - keyY;
            if (isIn) { dx = -dx; dy = -dy; }
            double maxAngle = Math.Clamp(MaxHandleAngleDegrees, 0, 89.9) * (Math.PI / 180);
            double angle = Math.Clamp(Math.Atan2(-dy, Math.Max(dx, 0)), -maxAngle, maxAngle); // y は下向き
            double slopePx = Math.Tan(angle);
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
            _primary = key;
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
            if (!_selection.Remove(key)) { _selection.Add(key); _primary = key; }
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
            // 変形ボックスのつまみ
            TransformBoxHandle box = HitTestTransformBox(x, y);
            if (box != TransformBoxHandle.None) { return new CurveHit(CurveHitKind.TransformHandle, default, -1, box); }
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
                case CurveHitKind.TransformHandle:
                    _gesture = CurveGesture.ScaleBox;
                    _boxHandle = hit.Box;
                    _gestureKey = default;
                    SnapshotSelection();
                    BeginScaleBox();
                    return true;
                case CurveHitKind.Key:
                    _primary = hit.Key;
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
                case CurveGesture.ScaleBox:
                    ApplyScaleBoxDrag(x, y, (mods & EditModifiers.Alt) != 0);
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
            // 時刻のスナップはつまんだキーの絶対 tick で行う(格子から外れたキーも格子へ乗る)。吸着はその後で上書き。
            double rawDelta = Time.PixelToTick(x) - Time.PixelToTick(_downX);
            long dt;
            if (_dragOrigin.TryGetValue(_gestureKey, out CurveKey grabbed))
            {
                double target = Time.Snap(grabbed.Tick + rawDelta);
                if (SnapToKeys && TryFindKeySnapTick(grabbed.Tick + rawDelta, out long snapped)) { target = snapped; }
                dt = (long)Math.Round(target) - grabbed.Tick;
            }
            else
            {
                dt = (long)Math.Round(Time.Snap(rawDelta));
            }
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
        /// <summary>選択キーのうち最も早い時刻(ビューのレートの tick)。選択が無ければ null。</summary>
        public long? SelectedEarliestTick()
        {
            long? earliest = null;
            foreach ((KeyRef r, CurveKey k) in SelectedKeys())
            {
                long tick = ToViewTick(r.Curve, k.Tick);
                if (earliest is not long e || tick < e) { earliest = tick; }
            }
            return earliest;
        }

        /// <summary>
        /// 選択キーを時間方向へまとめてずらす(間隔は保つ・1 編集)。<paramref name="deltaTicks"/> はビューのレートの tick。
        /// 未選択キーと同じ時刻に重なる場合は**何もしない**(false。キーを消さない = <see cref="ScaleSelected"/> と同じ規則)。
        /// </summary>
        public bool OffsetSelectedTime(long deltaTicks)
        {
            if (_selection.Count == 0) { return false; }
            if (deltaTicks == 0) { return true; }
            var moves = new List<(KeyRef Ref, CurveKey Key, long Tick)>();
            foreach ((KeyRef r, CurveKey k) in SelectedKeys())
            {
                TimeRate rate = _tracks[r.Curve].Model.Rate;
                long delta = rate == Time.Rate ? deltaTicks : rate.SecondsToTickRounded(Time.Rate.TicksToSeconds(deltaTicks));
                moves.Add((r, k, k.Tick + delta));
            }
            foreach (IGrouping<int, (KeyRef Ref, CurveKey Key, long Tick)> curve in moves.GroupBy(m => m.Ref.Curve))
            {
                var targets = curve.Select(m => m.Tick).ToHashSet();
                if (targets.Count != curve.Count()) { return false; } // レート換算で潰れる
                foreach (CurveKey k in _tracks[curve.Key].Model.Keys)
                {
                    if (!IsSelected(new KeyRef(curve.Key, k.Id)) && targets.Contains(k.Tick)) { return false; }
                }
            }
            using (BeginEditScope())
            {
                // 進む向きの先頭から動かす(移動中に選択キー同士が重ならない)。
                foreach ((KeyRef r, CurveKey k, long tick) in deltaTicks > 0 ? moves.OrderByDescending(m => m.Key.Tick) : moves.OrderBy(m => m.Key.Tick))
                {
                    _tracks[r.Curve].Model.SetKey(k.WithTick(tick));
                }
            }
            return true;
        }

        /// <summary>選択キーのうち最も早いものが <paramref name="tick"/> に来るよう、選択全体をずらす(<see cref="OffsetSelectedTime"/>)。</summary>
        public bool MoveSelectedTimeTo(long tick) =>
            SelectedEarliestTick() is long earliest && OffsetSelectedTime(tick - earliest);

        private long ToViewTick(int curve, long tick)
        {
            TimeRate rate = _tracks[curve].Model.Rate;
            return rate == Time.Rate ? tick : Time.Rate.SecondsToTickRounded(rate.TicksToSeconds(tick));
        }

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
        /// 選択キーの片側の重み(秒)を数値で入れる(1 編集)。その側を重み付きにしてから値を入れる = 数値を打てば効く。
        /// 値は [0, 隣の区間長] に丸める(評価の頭打ちと同じ範囲。ドラッグと揃える)。重みを持てないトラックのキーと、
        /// その側に区間が無いキー(先頭の入側・末尾の出側)は触らない。
        /// </summary>
        public void SetSelectedWeight(bool inSide, double seconds)
        {
            if (_selection.Count == 0 || !double.IsFinite(seconds)) { return; }
            using (BeginEditScope())
            {
                foreach ((KeyRef r, CurveKey k) in SelectedKeys().ToList())
                {
                    if (!_tracks[r.Curve].Model.SupportsWeightedTangents) { continue; }
                    double segment = AdjacentSegmentSeconds(r.Curve, k, inSide);
                    if (segment <= 0) { continue; }
                    float w = (float)Math.Clamp(seconds, 0, segment);
                    CurveKey next = inSide
                        ? k with { Weights = k.Weights | TangentWeight.In, InWeight = w }
                        : k with { Weights = k.Weights | TangentWeight.Out, OutWeight = w };
                    if (next != k) { _tracks[r.Curve].Model.SetKey(next); }
                }
            }
        }

        /// <summary>
        /// 選択の重みの共通値(数値入力欄の表示用。秒)。その側が重み付きのキーだけを見て、全部同じなら値・違えば/1 つも無ければ null。
        /// 重みを持てないトラックのキーは数えない。
        /// </summary>
        public (double? InWeight, double? OutWeight) SelectedCommonWeights()
        {
            double? win = null, wout = null;
            bool inAny = false, outAny = false, inSame = true, outSame = true;
            foreach ((KeyRef r, CurveKey k) in SelectedKeys())
            {
                if (!_tracks[r.Curve].Model.SupportsWeightedTangents) { continue; }
                if (k.IsInWeighted)
                {
                    if (!inAny) { win = k.InWeight; inAny = true; } else { inSame &= win == k.InWeight; }
                }
                if (k.IsOutWeighted)
                {
                    if (!outAny) { wout = k.OutWeight; outAny = true; } else { outSame &= wout == k.OutWeight; }
                }
            }
            return (inAny && inSame ? win : null, outAny && outSame ? wout : null);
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
        /// 選択キーを時間/値方向にスケール(ピボット基準・1 編集)。tick は丸める。傾きは 値倍率/時間倍率、重み(秒)は時間倍率を掛ける。
        /// 縮小で同じカーブのキーが同 tick に潰れる、または未選択キーの tick に重なる場合は**何もしない**(false。キーを消さない)。
        /// </summary>
        public bool ScaleSelected(double timeFactor, double valueFactor, long pivotTick, double pivotValue)
        {
            if (_selection.Count == 0) { return false; }
            if (!double.IsFinite(timeFactor) || !double.IsFinite(valueFactor) || timeFactor <= 0) { return false; }
            var origin = SelectedKeys().ToDictionary(p => p.Ref, p => p.Key);
            OpenEdit();
            bool ok = ApplyScaled(origin, pivotTick, timeFactor, (_, v) => (float)(pivotValue + (v - pivotValue) * valueFactor), valueFactor);
            CloseEdit(false);
            _normRangesDirty = true;
            Invalidated?.Invoke();
            return ok;
        }

        /// <summary>選択キーの時間だけを <paramref name="factor"/> 倍にする(Retime・1 編集)。衝突するなら何もしない(false)。</summary>
        public bool RetimeSelected(double factor, RetimePivot pivot)
        {
            if (_selection.Count == 0) { return false; }
            if (!double.IsFinite(factor) || factor <= 0) { return false; }
            var origin = SelectedKeys().ToDictionary(p => p.Ref, p => p.Key);
            long first = origin.Values.Min(k => k.Tick);
            long last = origin.Values.Max(k => k.Tick);
            long pivotTick = pivot switch
            {
                RetimePivot.Last => last,
                RetimePivot.Playhead => PlayheadTick ?? first,
                _ => first,
            };
            OpenEdit();
            bool ok = ApplyScaled(origin, pivotTick, factor, (_, v) => v, 1);
            CloseEdit(false);
            Invalidated?.Invoke();
            return ok;
        }

        /// <summary>
        /// 拡縮の中核: <paramref name="origin"/>(開始時のキー)から新しい tick/値を計算して書く。時間は <paramref name="pivotTick"/> 基準で
        /// <paramref name="timeFactor"/> 倍、値は <paramref name="mapValue"/>(カーブ番号, 元の値)、傾きは valueFactor/timeFactor 倍、
        /// 重みは timeFactor 倍。結果の tick が同じカーブの他キー(選択同士・未選択)と重なるなら何も書かずに false。
        /// 適用順はピボットからの遠近で決め、選択同士が途中で重ならないようにする(拡大 = 遠い順、縮小 = 近い順)。
        /// </summary>
        private bool ApplyScaled(IReadOnlyDictionary<KeyRef, CurveKey> origin, long pivotTick, double timeFactor, Func<int, float, float> mapValue, double valueFactor)
        {
            var targets = new List<(KeyRef Ref, CurveKey Next, long CurTick)>(origin.Count);
            var taken = new HashSet<(int Curve, long Tick)>();
            float slopeScale = (float)(valueFactor / timeFactor);
            foreach ((KeyRef r, CurveKey k) in origin)
            {
                long tick = pivotTick + (long)Math.Round((k.Tick - pivotTick) * timeFactor);
                if (!taken.Add((r.Curve, tick))) { return false; } // 選択同士が潰れる
                foreach (CurveKey other in _tracks[r.Curve].Model.Keys)
                {
                    if (other.Tick == tick && !origin.ContainsKey(new KeyRef(r.Curve, other.Id))) { return false; } // 未選択キーに重なる
                }
                CurveKey next = k with
                {
                    Tick = tick,
                    Value = mapValue(r.Curve, k.Value),
                    InSlope = k.InSlope * slopeScale,
                    OutSlope = k.OutSlope * slopeScale,
                    InWeight = (float)(k.InWeight * timeFactor),
                    OutWeight = (float)(k.OutWeight * timeFactor),
                };
                long cur = TryGetKey(r, out CurveKey now) ? now.Tick : k.Tick;
                targets.Add((r, next, cur));
            }
            // 現在位置 → 目標で、ピボットから離れる移動は遠い順、近づく移動は近い順(同じ倍率なら全キーが同じ向き)。
            targets.Sort((a, b) =>
            {
                long da = Math.Abs(a.CurTick - pivotTick), db = Math.Abs(b.CurTick - pivotTick);
                bool outward = Math.Abs(a.Next.Tick - pivotTick) >= Math.Abs(a.CurTick - pivotTick);
                return outward ? db.CompareTo(da) : da.CompareTo(db);
            });
            foreach ((KeyRef r, CurveKey next, _) in targets)
            {
                if (TryGetKey(r, out CurveKey now) && now != next) { _tracks[r.Curve].Model.SetKey(next); }
            }
            return true;
        }

        // ---- 変形ボックス ----

        /// <summary>
        /// 変形ボックスの矩形(px: x0,y0,x1,y1)。<see cref="ShowTransformBox"/> かつ表示中の選択キーが 2 つ以上のときだけ。
        /// キーの外接矩形に <see cref="TransformBoxPadding"/> を足した大きさ。
        /// </summary>
        public (double X0, double Y0, double X1, double Y1)? TransformBox
        {
            get
            {
                if (!_showTransformBox || _selection.Count < 2 || _gesture == CurveGesture.BoxSelect) { return null; }
                double x0 = double.MaxValue, y0 = double.MaxValue, x1 = double.MinValue, y1 = double.MinValue;
                int n = 0;
                foreach ((KeyRef r, CurveKey k) in SelectedKeys())
                {
                    if (!_tracks[r.Curve].IsVisible || !_tracks[r.Curve].IsEditable) { continue; }
                    (double x, double y) = KeyToPixel(r.Curve, k);
                    x0 = Math.Min(x0, x); x1 = Math.Max(x1, x);
                    y0 = Math.Min(y0, y); y1 = Math.Max(y1, y);
                    n++;
                }
                if (n < 2) { return null; }
                double pad = TransformBoxPadding;
                return (x0 - pad, y0 - pad, x1 + pad, y1 + pad);
            }
        }

        /// <summary>つまみの中心(px)。</summary>
        public static (double X, double Y) TransformHandlePosition((double X0, double Y0, double X1, double Y1) box, TransformBoxHandle handle)
        {
            double cx = (box.X0 + box.X1) * 0.5, cy = (box.Y0 + box.Y1) * 0.5;
            return handle switch
            {
                TransformBoxHandle.Left => (box.X0, cy),
                TransformBoxHandle.Right => (box.X1, cy),
                TransformBoxHandle.Top => (cx, box.Y0),
                TransformBoxHandle.Bottom => (cx, box.Y1),
                TransformBoxHandle.TopLeft => (box.X0, box.Y0),
                TransformBoxHandle.TopRight => (box.X1, box.Y0),
                TransformBoxHandle.BottomLeft => (box.X0, box.Y1),
                TransformBoxHandle.BottomRight => (box.X1, box.Y1),
                _ => (cx, cy),
            };
        }

        /// <summary>つまみの一覧(ヒットテストは角を先に見る)。</summary>
        public static readonly TransformBoxHandle[] AllTransformHandles =
        {
            TransformBoxHandle.TopLeft, TransformBoxHandle.TopRight, TransformBoxHandle.BottomLeft, TransformBoxHandle.BottomRight,
            TransformBoxHandle.Left, TransformBoxHandle.Right, TransformBoxHandle.Top, TransformBoxHandle.Bottom,
        };

        private TransformBoxHandle HitTestTransformBox(double x, double y)
        {
            if (TransformBox is not { } box) { return TransformBoxHandle.None; }
            double r = Math.Max(TransformHandleSize, HandleHitRadius);
            foreach (TransformBoxHandle h in AllTransformHandles)
            {
                (double hx, double hy) = TransformHandlePosition(box, h);
                if (Math.Abs(x - hx) <= r && Math.Abs(y - hy) <= r) { return h; }
            }
            return TransformBoxHandle.None;
        }

        private void BeginScaleBox()
        {
            _scaleT0 = _dragOrigin.Values.Min(k => k.Tick);
            _scaleT1 = _dragOrigin.Values.Max(k => k.Tick);
            _scaleV0 = _dragOrigin.Min(p => ToDisplay(p.Key.Curve, p.Value.Value));
            _scaleV1 = _dragOrigin.Max(p => ToDisplay(p.Key.Curve, p.Value.Value));
            _lastTimeFactor = 1;
        }

        private void ApplyScaleBoxDrag(double x, double y, bool fromCenter)
        {
            bool left = _boxHandle is TransformBoxHandle.Left or TransformBoxHandle.TopLeft or TransformBoxHandle.BottomLeft;
            bool right = _boxHandle is TransformBoxHandle.Right or TransformBoxHandle.TopRight or TransformBoxHandle.BottomRight;
            bool top = _boxHandle is TransformBoxHandle.Top or TransformBoxHandle.TopLeft or TransformBoxHandle.TopRight;
            bool bottom = _boxHandle is TransformBoxHandle.Bottom or TransformBoxHandle.BottomLeft or TransformBoxHandle.BottomRight;

            // 時間: つまんだ辺を動かし、反対の辺(Alt なら中心)を基点にする。元の幅が 0 なら拡縮しない。
            double timeFactor = 1;
            long pivotTick = _scaleT0;
            if ((left || right) && _scaleT1 > _scaleT0)
            {
                double pivot = fromCenter ? (_scaleT0 + _scaleT1) * 0.5 : (left ? _scaleT1 : _scaleT0);
                double edge = left ? _scaleT0 : _scaleT1;
                double moved = Time.Snap(edge + Time.PixelToTick(x) - Time.PixelToTick(_downX));
                timeFactor = Math.Max(1e-3, (moved - pivot) / (edge - pivot));
                pivotTick = (long)Math.Round(pivot);
            }
            // 値(表示空間): 上辺 = 大きい値。反転(負の倍率)も許す。
            double valueFactor = 1;
            double pivotDisplay = _scaleV0;
            if ((top || bottom) && _scaleV1 > _scaleV0)
            {
                pivotDisplay = fromCenter ? (_scaleV0 + _scaleV1) * 0.5 : (top ? _scaleV0 : _scaleV1);
                double edge = top ? _scaleV1 : _scaleV0;
                double moved = edge + Values.PixelToValue(y) - Values.PixelToValue(_downY);
                valueFactor = (moved - pivotDisplay) / (edge - pivotDisplay);
            }
            float MapValue(int curve, float v) =>
                (float)SnapValue(FromDisplay(curve, pivotDisplay + (ToDisplay(curve, v) - pivotDisplay) * valueFactor));
            // 衝突する倍率は採らず、直前に通った時間倍率で値だけ更新する(ドラッグ中にキーを消さない)。
            if (ApplyScaled(_dragOrigin, pivotTick, timeFactor, MapValue, valueFactor))
            {
                _lastTimeFactor = timeFactor;
            }
            else
            {
                ApplyScaled(_dragOrigin, pivotTick, _lastTimeFactor, MapValue, valueFactor);
            }
        }

        // ---- 吸着 ----

        /// <summary>
        /// <paramref name="tick"/> から <see cref="KeySnapDistance"/> px 以内で最も近い吸着先(未選択・表示中のキーの tick、再生ヘッド)。
        /// </summary>
        public bool TryFindKeySnapTick(double tick, out long snapped)
        {
            long found = 0;
            double limit = KeySnapDistance * Time.TicksPerPixel;
            double best = double.MaxValue;
            void Consider(long candidate)
            {
                double d = Math.Abs(candidate - tick);
                if (d <= limit && d < best) { best = d; found = candidate; }
            }
            if (PlayheadTick is long ph) { Consider(ph); }
            for (int c = 0; c < _tracks.Count; c++)
            {
                if (!_tracks[c].IsVisible) { continue; }
                foreach (CurveKey k in _tracks[c].Model.Keys)
                {
                    var r = new KeyRef(c, k.Id);
                    if (_dragOrigin.ContainsKey(r) || _selection.Contains(r)) { continue; }
                    Consider(k.Tick);
                }
            }
            snapped = found;
            return best < double.MaxValue;
        }

        // ---- 整列 / 等間隔 ----

        /// <summary>選択キーの値を 最小 / 最大 / 平均 に揃える(1 編集。値はモデル値で比べる)。</summary>
        public void AlignSelectedValues(ValueAlignMode mode)
        {
            List<(KeyRef Ref, CurveKey Key)> keys = SelectedKeys().ToList();
            if (keys.Count < 2) { return; }
            float target = mode switch
            {
                ValueAlignMode.Min => keys.Min(p => p.Key.Value),
                ValueAlignMode.Max => keys.Max(p => p.Key.Value),
                _ => (float)keys.Average(p => p.Key.Value),
            };
            OpenEdit();
            foreach ((KeyRef r, CurveKey k) in keys)
            {
                if (k.Value != target) { _tracks[r.Curve].Model.SetKey(k.WithValue(target)); }
            }
            CloseEdit(false);
        }

        /// <summary>
        /// 選択キーの時刻を 最初 / 最後 に揃える(1 編集)。同じカーブの中では 1 キーしかその tick に置けないので、
        /// 目標に近いキーから順に置き、行き先が埋まっているキーは動かさない(戻り値 = 動かせなかった数)。
        /// </summary>
        public int AlignSelectedTimes(TimeAlignMode mode)
        {
            List<(KeyRef Ref, CurveKey Key)> keys = SelectedKeys().ToList();
            if (keys.Count < 2) { return 0; }
            long target = mode == TimeAlignMode.Earliest ? keys.Min(p => p.Key.Tick) : keys.Max(p => p.Key.Tick);
            int skipped = 0;
            OpenEdit();
            foreach ((KeyRef r, CurveKey k) in keys.OrderBy(p => Math.Abs(p.Key.Tick - target)))
            {
                if (!TryMoveKeyTick(r, target)) { skipped++; }
            }
            CloseEdit(false);
            return skipped;
        }

        /// <summary>カーブごとに、選択キー(3 つ以上)の時刻を両端を固定して等間隔にする(1 編集。行き先が埋まっているキーは動かさない)。</summary>
        public void DistributeSelectedTimes()
        {
            OpenEdit();
            foreach (IGrouping<int, (KeyRef Ref, CurveKey Key)> group in SelectedKeys().ToList().GroupBy(p => p.Ref.Curve))
            {
                List<(KeyRef Ref, CurveKey Key)> sorted = group.OrderBy(p => p.Key.Tick).ToList();
                if (sorted.Count < 3) { continue; }
                long t0 = sorted[0].Key.Tick, t1 = sorted[^1].Key.Tick;
                var targets = new List<(KeyRef Ref, long From, long To)>();
                for (int i = 1; i < sorted.Count - 1; i++)
                {
                    targets.Add((sorted[i].Ref, sorted[i].Key.Tick, t0 + (long)Math.Round((t1 - t0) * (double)i / (sorted.Count - 1))));
                }
                // 右へ動くキーは右側から、左へ動くキーは左側から(選択同士の一時衝突を避ける)。
                foreach ((KeyRef r, _, long to) in targets.Where(t => t.To > t.From).OrderByDescending(t => t.From))
                {
                    TryMoveKeyTick(r, to);
                }
                foreach ((KeyRef r, _, long to) in targets.Where(t => t.To < t.From).OrderBy(t => t.From))
                {
                    TryMoveKeyTick(r, to);
                }
            }
            CloseEdit(false);
        }

        /// <summary>カーブごとに、選択キー(3 つ以上)の値を両端を固定して時刻に比例して並べる(1 編集)。</summary>
        public void DistributeSelectedValues()
        {
            OpenEdit();
            foreach (IGrouping<int, (KeyRef Ref, CurveKey Key)> group in SelectedKeys().ToList().GroupBy(p => p.Ref.Curve))
            {
                List<(KeyRef Ref, CurveKey Key)> sorted = group.OrderBy(p => p.Key.Tick).ToList();
                if (sorted.Count < 3) { continue; }
                CurveKey a = sorted[0].Key, b = sorted[^1].Key;
                for (int i = 1; i < sorted.Count - 1; i++)
                {
                    CurveKey k = sorted[i].Key;
                    double u = (double)(k.Tick - a.Tick) / (b.Tick - a.Tick);
                    float v = (float)(a.Value + (b.Value - a.Value) * u);
                    if (v != k.Value) { _tracks[sorted[i].Ref.Curve].Model.SetKey(k.WithValue(v)); }
                }
            }
            CloseEdit(false);
        }

        // 行き先の tick が同じカーブの別キーで埋まっていなければ動かす(キーを消さない)。
        private bool TryMoveKeyTick(KeyRef r, long tick)
        {
            if (!TryGetKey(r, out CurveKey k)) { return false; }
            if (k.Tick == tick) { return true; }
            foreach (CurveKey other in _tracks[r.Curve].Model.Keys)
            {
                if (other.Tick == tick && other.Id != k.Id) { return false; }
            }
            _tracks[r.Curve].Model.SetKey(k.WithTick(tick));
            return true;
        }

        // ---- 接線操作 ----

        /// <summary>
        /// 主キー(<see cref="PrimaryKey"/>)の接線を他の選択キーへ写す(1 編集)。モード・傾き・重み(重みを持てるモデルだけ)を写す。
        /// 主キーが Auto 系なら傾きは各キーで再計算される。主キーが無い / 他に選択が無ければ何もしない(false)。
        /// </summary>
        public bool MatchTangentsToPrimary()
        {
            if (PrimaryKey is not KeyRef primary || !TryGetKey(primary, out CurveKey src)) { return false; }
            List<(KeyRef Ref, CurveKey Key)> others = SelectedKeys().Where(p => p.Ref != primary).ToList();
            if (others.Count == 0) { return false; }
            OpenEdit();
            foreach ((KeyRef r, CurveKey k) in others)
            {
                CurveKey next = k with { TangentMode = src.TangentMode, InSlope = src.InSlope, OutSlope = src.OutSlope };
                if (_tracks[r.Curve].Model.SupportsWeightedTangents)
                {
                    next = next with { Weights = src.Weights, InWeight = src.InWeight, OutWeight = src.OutWeight };
                }
                if (next != k) { _tracks[r.Curve].Model.SetKey(next); }
            }
            CloseEdit(false);
            return true;
        }

        /// <summary>入と出が別々(Broken)の選択キーを、両側の平均の傾きで連動(User)にする(1 編集)。</summary>
        public void UnifyTangentsOfSelected()
        {
            OpenEdit();
            foreach ((KeyRef r, CurveKey k) in SelectedKeys().ToList())
            {
                if (k.TangentMode != TangentMode.Broken) { continue; }
                float avg = (k.InSlope + k.OutSlope) * 0.5f;
                _tracks[r.Curve].Model.SetKey(k with { TangentMode = TangentMode.User, InSlope = avg, OutSlope = avg });
            }
            CloseEdit(false);
        }

        /// <summary>重み付きの側の重みを、隣の区間長の 1/3(= 重み無しと同じ張り)に戻す(1 編集)。</summary>
        public void ResetWeightsOfSelected()
        {
            OpenEdit();
            foreach ((KeyRef r, CurveKey k) in SelectedKeys().ToList())
            {
                if (!_tracks[r.Curve].Model.SupportsWeightedTangents || k.Weights == TangentWeight.None) { continue; }
                CurveKey next = k;
                if (k.IsInWeighted) { next = next with { InWeight = (float)(AdjacentSegmentSeconds(r.Curve, k, isIn: true) / 3) }; }
                if (k.IsOutWeighted) { next = next with { OutWeight = (float)(AdjacentSegmentSeconds(r.Curve, k, isIn: false) / 3) }; }
                if (next != k) { _tracks[r.Curve].Model.SetKey(next); }
            }
            CloseEdit(false);
        }

        /// <summary>カーブ上へキーを追加して選択する(ダブルクリック)。形を変えない(<see cref="InsertKeyPreservingShape"/>)。</summary>
        public KeyRef? AddKeyOnCurve(int curve, double x)
        {
            if (curve < 0 || curve >= _tracks.Count || !_tracks[curve].IsEditable) { return null; }
            ICurveModel m = _tracks[curve].Model;
            long tick = Time.PixelToTickSnapped(x);
            OpenEdit();
            uint id = InsertKeyPreservingShape(m, tick);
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
        /// 指定 tick にキーを打つ(再生ヘッド / ポインタ位置へのキー挿入)。曲線の形は変えない(<see cref="InsertKeyPreservingShape"/>。
        /// 既にキーがある時刻はそのキーを選ぶだけ)。対象 = 選択キーのあるカーブ、選択が無ければ表示中の編集可能な全カーブ。
        /// 打ったキーを選択する。戻り値 = 対象にしたカーブの数。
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
                long t = m.Rate == Time.Rate ? tick : m.Rate.SecondsToTickRounded(Time.Rate.TicksToSeconds(tick));
                added.Add(new KeyRef(c, InsertKeyPreservingShape(m, t)));
            }
            CloseEdit(false);
            SelectMany(added);
            return added.Count;
        }

        /// <summary>
        /// 曲線の形を変えずにキーを 1 つ足す(DCC の「形状維持の挿入」)。戻り値 = そのキーの Id。
        /// <list type="bullet">
        ///   <item>既にその時刻のキーがあれば何もしない(置き換えると接線が失われる)。</item>
        ///   <item>区間の中: <see cref="CurveMath.SplitKeySegment"/> の値・傾き(重み付きなら両側の重み)で置く。</item>
        ///   <item>範囲の外: 外挿の値と傾きで置く(外挿区間の形までは保たない)。</item>
        ///   <item>隣のキーの Auto / AutoSmooth は、キーが増えると傾きが再計算されて形が変わる = 今の傾きのまま User に固定する。</item>
        /// </list>
        /// </summary>
        private static uint InsertKeyPreservingShape(ICurveModel m, long t)
        {
            IReadOnlyList<CurveKey> keys = m.Keys;
            if (keys.Count == 0)
            {
                return m.AddKey(t, 0);
            }
            int next = 0;
            while (next < keys.Count && keys[next].Tick < t) { next++; }
            if (next < keys.Count && keys[next].Tick == t)
            {
                return keys[next].Id;
            }
            int prev = next - 1;
            uint? prevId = prev >= 0 ? keys[prev].Id : null;
            uint? nextId = next < keys.Count ? keys[next].Id : null;

            float value;
            float slope;
            CurveInterpolation interpolation;
            CurveMath.SegmentSplit? split = null;
            if (prevId.HasValue && nextId.HasValue)
            {
                CurveKey a = keys[prev], b = keys[next];
                double seconds = m.Rate.TicksToSeconds(b.Tick - a.Tick);
                split = CurveMath.SplitKeySegment(a, b, seconds, (double)(t - a.Tick) / (b.Tick - a.Tick));
                value = split.Value.Value;
                slope = split.Value.Slope;
                interpolation = a.Interpolation;
            }
            else
            {
                // 範囲外: 外挿の値と、その点の傾き(中心差分)。
                value = m.Evaluate(t);
                double h = 0.5;
                double dt = m.Rate.TicksToSeconds(2 * h);
                slope = dt > 0 ? (float)((m.Evaluate(t + h) - m.Evaluate(t - h)) / dt) : 0;
                interpolation = nextId.HasValue ? CurveInterpolation.Cubic : keys[prev].Interpolation;
            }

            // 隣の Auto 系を今の傾きで固定する(Flat は傾き 0 のままで隣に依らない)。重み付きの分割は隣の片側に重みを持たせる。
            void Freeze(uint? id, Func<CurveKey, CurveKey>? shape)
            {
                if (id is not uint keyId || !m.TryGetKey(keyId, out CurveKey k)) { return; }
                CurveKey frozen = k.TangentMode is TangentMode.Auto or TangentMode.AutoSmooth ? k with { TangentMode = TangentMode.User } : k;
                if (shape != null) { frozen = shape(frozen); }
                if (frozen != k) { m.SetKey(frozen); }
            }
            bool weighted = split is { Weighted: true } && m.SupportsWeightedTangents;
            Freeze(prevId, weighted ? k => k with { Weights = k.Weights | TangentWeight.Out, OutWeight = (float)split!.Value.LeftOutWeight } : null);
            Freeze(nextId, weighted ? k => k with { Weights = k.Weights | TangentWeight.In, InWeight = (float)split!.Value.RightInWeight } : null);

            uint id = m.AddKey(t, value, m.IsStepOnly ? CurveInterpolation.Constant : interpolation, TangentMode.User);
            if (m.TryGetKey(id, out CurveKey placed))
            {
                CurveKey shaped = placed.WithSlopes(slope, slope);
                if (weighted)
                {
                    shaped = shaped with
                    {
                        Weights = TangentWeight.Both,
                        InWeight = (float)split!.Value.InWeight,
                        OutWeight = (float)split.Value.OutWeight,
                    };
                }
                m.SetKey(shaped);
            }
            return id;
        }

        // ---- コピー / ペースト ----

        /// <summary>選択キーをコピー(モデルは変えない)。空選択なら空のクリップボード。</summary>
        public CurveClipboard CopySelected()
        {
            // 時刻はビューのレートの tick で持つ(トラックのレートが違えば換算する。通常は同じ = そのまま)。
            TimeRate rate = Time.Rate;
            var list = new List<(int, CurveKey)>();
            long origin = long.MaxValue;
            foreach ((KeyRef r, CurveKey k) in SelectedKeys())
            {
                TimeRate trackRate = _tracks[r.Curve].Model.Rate;
                long tick = trackRate == rate ? k.Tick : rate.SecondsToTickRounded(trackRate.TicksToSeconds(k.Tick));
                list.Add((r.Curve, k with { Tick = tick }));
                if (tick < origin) { origin = tick; }
            }
            list.Sort((a, b) => a.Item2.Tick.CompareTo(b.Item2.Tick));
            return new CurveClipboard(list, list.Count == 0 ? 0 : origin, rate);
        }

        /// <summary>コピーして削除。</summary>
        public CurveClipboard CutSelected()
        {
            CurveClipboard clip = CopySelected();
            DeleteSelected();
            return clip;
        }

        /// <summary>
        /// 貼り付け。先頭キーが <paramref name="atTick"/>(ビューのレート)に来るよう相対配置する。キーの形(補間・接線モード・
        /// 傾き・重み)をそのまま戻し、時刻は貼り付け先のレートへ秒で換算する。
        /// <list type="bullet">
        ///   <item>貼り付け先: コピー元が 1 本のカーブで、選択中のキーが 1 本の編集可能なカーブに収まっていればそのカーブ
        ///   (X からコピーして Y へ貼る)。それ以外は同じカーブ番号(無い番号は捨てる)。</item>
        ///   <item>重みは貼り付け先が重み付きタンジェントを持てるときだけ戻す(持てなければ重み無し = 形が変わりうる)。</item>
        ///   <item>同 tick の既存キーは置換。レート換算で貼るキー同士が同じ tick に丸まったら先のキーを残す。</item>
        /// </list>
        /// 貼ったキーを選択する。戻り値 = 貼った数。
        /// </summary>
        public int Paste(CurveClipboard clip, long atTick)
        {
            if (clip.IsEmpty) { return 0; }
            int? retarget = PasteTarget(clip);
            var added = new List<KeyRef>();
            var used = new HashSet<(int Curve, long Tick)>();
            OpenEdit();
            foreach ((int sourceCurve, CurveKey k) in clip.Keys)
            {
                int curve = retarget ?? sourceCurve;
                if (curve < 0 || curve >= _tracks.Count || !_tracks[curve].IsEditable) { continue; }
                ICurveModel m = _tracks[curve].Model;
                long at = m.Rate == Time.Rate ? atTick : m.Rate.SecondsToTickRounded(Time.Rate.TicksToSeconds(atTick));
                long tick = at + clip.OffsetIn(k.Tick, m.Rate);
                if (!used.Add((curve, tick))) { continue; }
                CurveInterpolation interpolation = m.IsStepOnly ? CurveInterpolation.Constant : k.Interpolation;
                uint id = m.AddKey(tick, k.Value, interpolation, k.TangentMode);
                bool weighted = m.SupportsWeightedTangents && k.Weights != TangentWeight.None;
                if ((!k.HasAutoTangents || weighted) && m.TryGetKey(id, out CurveKey placed))
                {
                    CurveKey shaped = k.HasAutoTangents ? placed : placed.WithSlopes(k.InSlope, k.OutSlope);
                    if (weighted)
                    {
                        shaped = shaped with { Weights = k.Weights, InWeight = k.InWeight, OutWeight = k.OutWeight };
                    }
                    m.SetKey(shaped);
                }
                added.Add(new KeyRef(curve, id));
            }
            CloseEdit(false);
            SelectMany(added);
            return added.Count;
        }

        /// <summary>1 本のカーブのコピーを、選択中の別の 1 本へ貼るときの貼り付け先(該当しなければ null = 同じカーブ番号)。</summary>
        private int? PasteTarget(CurveClipboard clip)
        {
            if (!clip.IsSingleCurve || _selection.Count == 0) { return null; }
            int curve = _selection.First().Curve;
            if (_selection.Any(r => r.Curve != curve) || curve >= _tracks.Count || !_tracks[curve].IsEditable) { return null; }
            return curve;
        }

        // ---- フレーミング ----

        /// <summary>
        /// 両軸を同じ倍率でズームする(ホイール)。片方の軸が拡大・縮小の上下限やスクロール範囲で頭打ちになるなら、
        /// もう片方もそこで止める = 縦横比を変えない(拡大しきってから戻すと横だけ潰れて見える、を起こさない)。
        /// 戻り値 = 実際に掛けた倍率(1 = 動かなかった)。
        /// </summary>
        public double ZoomBothAt(double pivotX, double pivotY, double factor)
        {
            double t = Time.AchievableZoomFactor(factor);
            double v = Values.AchievableZoomFactor(factor);
            double applied = factor >= 1 ? Math.Min(t, v) : Math.Max(t, v);
            if (!double.IsFinite(applied) || applied == 1 || (factor >= 1) != (applied >= 1)) { return 1; }
            Time.ZoomAt(pivotX, applied);
            Values.ZoomAt(pivotY, applied);
            return applied;
        }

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
