using System;
using System.Collections.Generic;
using System.Globalization;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Documents;
using Avalonia.Controls.Primitives;
using Avalonia.Controls.Metadata;
using Avalonia.Data;
using Avalonia.Input;
using Avalonia.Media;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Controls.Curves
{
    /// <summary>
    /// カーブエディタの描画 + 入力配線(薄い層)。編集ロジックは <see cref="CurveEditorState"/>、
    /// 時間軸は <see cref="TimeViewport"/> を他ビューと共有する。要素を持たず自前描画。
    /// <para>
    /// 操作: 左ドラッグ = キー移動 / ハンドル編集 / 矩形選択(Shift = 加算選択)、ダブルクリック = カーブ上へキー追加、
    /// ホイール = 両軸ズーム(Ctrl = 時間軸のみ、Alt = 値軸のみ、Shift = 横スクロール)、中/右ドラッグ = 両軸パン、
    /// Shift+ドラッグ = 軸ロック(最初に大きく動いた軸だけ)。ホバー = キーの時刻/値ラベル。外挿区間は点線。
    /// Esc = ジェスチャ取消(無ければ選択解除)、Delete = 選択削除、Home = 全体表示、F = 選択を表示、Ctrl+A = 全選択、
    /// Ctrl+C/X/V = コピー/カット/再生ヘッドへ貼り付け(<see cref="Clipboard"/>)、Insert = 再生ヘッドへキー挿入
    /// (<see cref="IsPlayheadVisible"/> = false のビュー=シーケンサーに属さない単体カーブ編集では、どちらもポインタ位置の時刻へ)、
    /// 1/2/3 = 補間(Constant/Linear/Cubic)、矢印 = ナッジ(Shift で ×10)、N = 正規化表示。右クリック(動かさず離す) = コンテキストメニュー
    /// (キー追加 / 削除 / 補間 / タンジェントモード / 全選択 / 全体表示。<see cref="CreateContextMenu"/>)。
    /// それ以外のバインドはホストが <see cref="State"/> の公開メソッドへ結ぶ。
    /// </para>
    /// <para>擬似クラス: <c>:dragging</c>(ジェスチャ中)。色は StyledProperty、既定は <c>Themes/CurveEditorView.axaml</c>。</para>
    /// </summary>
    [PseudoClasses(":dragging")]
    public class CurveEditorView : Control
    {
        public static readonly StyledProperty<CurveEditorState?> StateProperty =
            AvaloniaProperty.Register<CurveEditorView, CurveEditorState?>(nameof(State));

        public static readonly StyledProperty<long> PlayheadProperty =
            AvaloniaProperty.Register<CurveEditorView, long>(nameof(Playhead), defaultBindingMode: BindingMode.TwoWay);

        /// <summary>
        /// 再生ヘッドを持つか(シーケンサー等の時間軸に属するビューだけ true)。false なら描かず、吸着/Retime の基点にもせず、
        /// Insert/Ctrl+V はポインタ位置の時刻を使う。
        /// </summary>
        public static readonly StyledProperty<bool> IsPlayheadVisibleProperty =
            AvaloniaProperty.Register<CurveEditorView, bool>(nameof(IsPlayheadVisible), true);

        public static readonly StyledProperty<IBrush?> BackgroundProperty =
            AvaloniaProperty.Register<CurveEditorView, IBrush?>(nameof(Background));

        public static readonly StyledProperty<IBrush?> GridBrushProperty =
            AvaloniaProperty.Register<CurveEditorView, IBrush?>(nameof(GridBrush));

        public static readonly StyledProperty<IBrush?> AxisBrushProperty =
            AvaloniaProperty.Register<CurveEditorView, IBrush?>(nameof(AxisBrush));

        public static readonly StyledProperty<IBrush?> LabelBrushProperty =
            AvaloniaProperty.Register<CurveEditorView, IBrush?>(nameof(LabelBrush));

        public static readonly StyledProperty<IBrush?> KeyBrushProperty =
            AvaloniaProperty.Register<CurveEditorView, IBrush?>(nameof(KeyBrush));

        public static readonly StyledProperty<IBrush?> SelectedKeyBrushProperty =
            AvaloniaProperty.Register<CurveEditorView, IBrush?>(nameof(SelectedKeyBrush));

        public static readonly StyledProperty<IBrush?> HandleBrushProperty =
            AvaloniaProperty.Register<CurveEditorView, IBrush?>(nameof(HandleBrush));

        public static readonly StyledProperty<IBrush?> SelectionBoxBrushProperty =
            AvaloniaProperty.Register<CurveEditorView, IBrush?>(nameof(SelectionBoxBrush));

        public static readonly StyledProperty<IBrush?> PlayheadBrushProperty =
            AvaloniaProperty.Register<CurveEditorView, IBrush?>(nameof(PlayheadBrush));

        /// <summary>カーブの色(トラックの ColorIndex で引く。足りなければ巡回)。</summary>
        public static readonly StyledProperty<IReadOnlyList<IBrush>?> CurvePaletteProperty =
            AvaloniaProperty.Register<CurveEditorView, IReadOnlyList<IBrush>?>(nameof(CurvePalette));

        public static readonly StyledProperty<double> FontSizeProperty =
            TextElement.FontSizeProperty.AddOwner<CurveEditorView>();

        public static readonly StyledProperty<FontFamily> FontFamilyProperty =
            TextElement.FontFamilyProperty.AddOwner<CurveEditorView>();

        /// <summary>右ボタンをこの距離(px)未満しか動かさずに離したらコンテキストメニュー(それ以上はパン)。</summary>
        public const double ContextMenuClickTolerance = 4;

        private readonly TimeViewportInput _timeInput = new();
        private CurveEditorState? _subscribed;
        private bool _panning;
        private bool _panByRight;      // 右ボタンのパン: 動かさずに離せばコンテキストメニュー
        private double _panMoved;      // パン中の累積移動量(px)
        private double _panStartX, _panStartY;
        private double _panLastX, _panLastY;
        private bool _gestureCaptured;
        private double? _pointerX;     // ビュー上のポインタ位置(外なら null)。再生ヘッド無しの Insert/Ctrl+V の時刻

        static CurveEditorView()
        {
            AffectsRender<CurveEditorView>(StateProperty, PlayheadProperty, IsPlayheadVisibleProperty, BackgroundProperty, GridBrushProperty,
                AxisBrushProperty, LabelBrushProperty, KeyBrushProperty, SelectedKeyBrushProperty, HandleBrushProperty, SelectionBoxBrushProperty,
                PlayheadBrushProperty, CurvePaletteProperty, FontSizeProperty, FontFamilyProperty);
            StateProperty.Changed.AddClassHandler<CurveEditorView>((v, e) => v.OnStateChanged(e));
            PlayheadProperty.Changed.AddClassHandler<CurveEditorView>((v, _) => v.SyncPlayhead());
            IsPlayheadVisibleProperty.Changed.AddClassHandler<CurveEditorView>((v, _) => v.SyncPlayhead());
            FocusableProperty.OverrideDefaultValue<CurveEditorView>(true);
        }

        public CurveEditorView()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
            ClipToBounds = true;
        }

        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(CurveEditorView), nameof(CurveEditorView));

        public CurveEditorState? State { get => GetValue(StateProperty); set => SetValue(StateProperty, value); }
        public long Playhead { get => GetValue(PlayheadProperty); set => SetValue(PlayheadProperty, value); }
        public bool IsPlayheadVisible { get => GetValue(IsPlayheadVisibleProperty); set => SetValue(IsPlayheadVisibleProperty, value); }
        public IBrush? Background { get => GetValue(BackgroundProperty); set => SetValue(BackgroundProperty, value); }
        public IBrush? GridBrush { get => GetValue(GridBrushProperty); set => SetValue(GridBrushProperty, value); }
        public IBrush? AxisBrush { get => GetValue(AxisBrushProperty); set => SetValue(AxisBrushProperty, value); }
        public IBrush? LabelBrush { get => GetValue(LabelBrushProperty); set => SetValue(LabelBrushProperty, value); }
        public IBrush? KeyBrush { get => GetValue(KeyBrushProperty); set => SetValue(KeyBrushProperty, value); }
        public IBrush? SelectedKeyBrush { get => GetValue(SelectedKeyBrushProperty); set => SetValue(SelectedKeyBrushProperty, value); }
        public IBrush? HandleBrush { get => GetValue(HandleBrushProperty); set => SetValue(HandleBrushProperty, value); }
        public IBrush? SelectionBoxBrush { get => GetValue(SelectionBoxBrushProperty); set => SetValue(SelectionBoxBrushProperty, value); }
        public IBrush? PlayheadBrush { get => GetValue(PlayheadBrushProperty); set => SetValue(PlayheadBrushProperty, value); }
        public IReadOnlyList<IBrush>? CurvePalette { get => GetValue(CurvePaletteProperty); set => SetValue(CurvePaletteProperty, value); }
        public double FontSize { get => GetValue(FontSizeProperty); set => SetValue(FontSizeProperty, value); }
        public FontFamily FontFamily { get => GetValue(FontFamilyProperty); set => SetValue(FontFamilyProperty, value); }

        // ---- 状態購読 ----

        private void OnStateChanged(AvaloniaPropertyChangedEventArgs e)
        {
            if (_subscribed != null) { _subscribed.Invalidated -= OnStateInvalidated; }
            _subscribed = e.NewValue as CurveEditorState;
            if (_subscribed != null)
            {
                _subscribed.Invalidated += OnStateInvalidated;
                SyncPlayhead();
                PushSize(Bounds.Size);
            }
        }

        private void SyncPlayhead()
        {
            if (State != null) { State.PlayheadTick = IsPlayheadVisible ? Playhead : null; }
        }

        /// <summary>Insert/Ctrl+V の時刻。再生ヘッドがあればそれ、無ければポインタ位置(ビュー外なら null)。</summary>
        private long? ActionTick(CurveEditorState s) =>
            IsPlayheadVisible ? Playhead : _pointerX is double x ? s.Time.PixelToTickSnapped(x) : null;

        private void OnStateInvalidated() => InvalidateVisual();

        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            if (CurvePalette == null)
            {
                // 既定パレット = 軸色 X/Y/Z/W + アクセント(ホストのリソースで差し替え可)。
                var list = new List<IBrush>();
                foreach (string key in new[] { "ZenControlsAxisXBrush", "ZenControlsAxisYBrush", "ZenControlsAxisZBrush", "ZenControlsAxisWBrush", "ZenControlsAccentBrush" })
                {
                    if (this.TryFindResource(key, out object? res) && res is IBrush brush) { list.Add(brush); }
                }
                if (list.Count > 0) { SetCurrentValue(CurvePaletteProperty, list); }
            }
        }

        protected override void OnSizeChanged(SizeChangedEventArgs e)
        {
            base.OnSizeChanged(e);
            PushSize(e.NewSize);
        }

        private void PushSize(Size size)
        {
            CurveEditorState? s = State;
            if (s == null) { return; }
            if (size.Width > 0) { s.Time.PixelWidth = size.Width; }
            if (size.Height > 0) { s.Values.PixelHeight = size.Height; }
        }

        // ---- 描画 ----

        public override void Render(DrawingContext context)
        {
            Rect b = new(Bounds.Size);
            if (Background != null) { context.FillRectangle(Background, b); }
            CurveEditorState? s = State;
            if (s == null || b.Width <= 0 || b.Height <= 0) { return; }

            DrawGrid(context, s, b);
            DrawCurves(context, s, b);
            DrawKeysAndHandles(context, s);
            DrawTransformBox(context, s);
            DrawSelectionBox(context, s);
            DrawHoverLabel(context, s, b);
            DrawPlayhead(context, s, b);
        }

        private void DrawGrid(DrawingContext context, CurveEditorState s, Rect b)
        {
            IBrush? grid = GridBrush;
            IBrush? axis = AxisBrush;
            IBrush? label = LabelBrush;
            var gridPen = grid != null ? new Pen(grid, 1) : null;
            var axisPen = axis != null ? new Pen(axis, 1) : null;
            Typeface typeface = new(FontFamily);
            double fontSize = FontSize > 0 ? FontSize : 10;

            RulerTicks tt = s.Time.ComputeRulerTicks(64, 6);
            if (gridPen != null)
            {
                foreach (RulerTick t in tt.Major)
                {
                    double x = Math.Round(t.X) + 0.5;
                    context.DrawLine(gridPen, new Point(x, 0), new Point(x, b.Height));
                }
            }
            List<ValueTick> vt = s.Values.ComputeTicks(40);
            foreach (ValueTick v in vt)
            {
                double y = Math.Round(v.Y) + 0.5;
                Pen? pen = v.Value == 0 && axisPen != null ? axisPen : gridPen;
                if (pen != null) { context.DrawLine(pen, new Point(0, y), new Point(b.Width, y)); }
                if (label != null)
                {
                    var ft = new FormattedText(v.Label, CultureInfo.InvariantCulture, FlowDirection.LeftToRight, typeface, fontSize, label);
                    context.DrawText(ft, new Point(4, y - ft.Height - 1));
                }
            }
            // 時刻 0 の縦軸
            if (axisPen != null)
            {
                double x0 = Math.Round(s.Time.TickToPixel(0)) + 0.5;
                if (x0 >= 0 && x0 <= b.Width) { context.DrawLine(axisPen, new Point(x0, 0), new Point(x0, b.Height)); }
            }
        }

        private IBrush CurveBrush(int colorIndex)
        {
            IReadOnlyList<IBrush>? pal = CurvePalette;
            if (pal == null || pal.Count == 0) { return KeyBrush ?? Brushes.Gray; }
            return pal[((colorIndex % pal.Count) + pal.Count) % pal.Count];
        }

        private void DrawCurves(DrawingContext context, CurveEditorState s, Rect b)
        {
            const double step = 2; // px ごとにサンプル
            for (int c = 0; c < s.Tracks.Count; c++)
            {
                CurveEditorTrack t = s.Tracks[c];
                IReadOnlyList<CurveKey> keys = t.Model.Keys;
                if (!t.IsVisible || keys.Count == 0) { continue; }
                IBrush brush = CurveBrush(t.ColorIndex);
                double thickness = t.IsEditable ? 1.5 : 1;
                var solid = new Pen(brush, thickness);
                var dashed = new Pen(brush, 1, new DashStyle(new double[] { 4, 4 }, 0));
                double firstX = s.Time.TickToPixel(keys[0].Tick);
                double lastX = s.Time.TickToPixel(keys[^1].Tick);

                // 外挿区間(最初のキーより前 / 最後のキーより後)は点線、キー範囲内は実線。
                if (firstX > 0)
                {
                    context.DrawGeometry(null, dashed, SampleCurve(s, c, 0, Math.Min(firstX, b.Width), step));
                }
                if (lastX > firstX)
                {
                    context.DrawGeometry(null, solid, SampleCurve(s, c, Math.Max(0, firstX), Math.Min(lastX, b.Width), step));
                }
                if (lastX < b.Width)
                {
                    context.DrawGeometry(null, dashed, SampleCurve(s, c, Math.Max(0, lastX), b.Width, step));
                }
            }
        }

        /// <summary>[x0,x1] px の区間を step ごとにサンプルした折れ線。ステップ補間の段差を落とさないようキー位置でもサンプルする。</summary>
        private static StreamGeometry SampleCurve(CurveEditorState s, int c, double x0, double x1, double step)
        {
            ICurveModel m = s.Tracks[c].Model;
            IReadOnlyList<CurveKey> keys = m.Keys;
            var geo = new StreamGeometry();
            using (StreamGeometryContext g = geo.Open())
            {
                bool started = false;
                double startTick = s.Time.PixelToTick(x0);
                int ki = 0;
                while (ki < keys.Count && keys[ki].Tick <= startTick) { ki++; }
                for (double x = x0; ; x += step)
                {
                    bool last = x >= x1;
                    if (last) { x = x1; }
                    double tick = s.Time.PixelToTick(x);
                    while (ki < keys.Count && keys[ki].Tick < tick)
                    {
                        double kx = s.Time.TickToPixel(keys[ki].Tick);
                        AddPoint(g, ref started, kx, s.Values.ValueToPixel(s.ToDisplay(c, m.Evaluate(keys[ki].Tick - 1e-3))));
                        AddPoint(g, ref started, kx, s.Values.ValueToPixel(s.ToDisplay(c, keys[ki].Value)));
                        ki++;
                    }
                    AddPoint(g, ref started, x, s.Values.ValueToPixel(s.ToDisplay(c, m.Evaluate(tick))));
                    if (last) { break; }
                }
            }
            return geo;
        }

        private static void AddPoint(StreamGeometryContext g, ref bool started, double x, double y)
        {
            if (!double.IsFinite(y)) { return; }
            y = Math.Clamp(y, -1e5, 1e5);
            if (!started) { g.BeginFigure(new Point(x, y), false); started = true; }
            else { g.LineTo(new Point(x, y)); }
        }

        private void DrawKeysAndHandles(DrawingContext context, CurveEditorState s)
        {
            IBrush? keyBrush = KeyBrush;
            IBrush? selBrush = SelectedKeyBrush;
            IBrush? handleBrush = HandleBrush;
            var handlePen = handleBrush != null ? new Pen(handleBrush, 1) : null;
            const double r = 3.5;
            for (int c = 0; c < s.Tracks.Count; c++)
            {
                CurveEditorTrack t = s.Tracks[c];
                if (!t.IsVisible) { continue; }
                IBrush curveBrush = CurveBrush(t.ColorIndex);
                foreach (CurveKey k in t.Model.Keys)
                {
                    (double x, double y) = s.KeyToPixel(c, k);
                    bool selected = s.IsSelected(new KeyRef(c, k.Id));
                    if (selected && s.ShowsHandles(c, k, out bool showIn, out bool showOut) && handlePen != null)
                    {
                        if (showOut)
                        {
                            (double dx, double dy) = s.HandleOffsetOf(c, k, isIn: false);
                            context.DrawLine(handlePen, new Point(x, y), new Point(x + dx, y + dy));
                            context.DrawEllipse(handleBrush, null, new Point(x + dx, y + dy), 3, 3);
                        }
                        if (showIn)
                        {
                            (double dx, double dy) = s.HandleOffsetOf(c, k, isIn: true);
                            context.DrawLine(handlePen, new Point(x, y), new Point(x - dx, y - dy));
                            context.DrawEllipse(handleBrush, null, new Point(x - dx, y - dy), 3, 3);
                        }
                    }
                    IBrush? fill = selected ? selBrush : (t.IsEditable ? keyBrush : curveBrush);
                    if (fill == null) { continue; }
                    // ひし形(ステップ補間は四角)
                    if (k.Interpolation == CurveInterpolation.Constant)
                    {
                        context.FillRectangle(fill, new Rect(x - r, y - r, r * 2, r * 2));
                    }
                    else
                    {
                        var geo = new StreamGeometry();
                        using (StreamGeometryContext g = geo.Open())
                        {
                            g.BeginFigure(new Point(x, y - r - 1), true);
                            g.LineTo(new Point(x + r + 1, y));
                            g.LineTo(new Point(x, y + r + 1));
                            g.LineTo(new Point(x - r - 1, y));
                            g.EndFigure(true);
                        }
                        context.DrawGeometry(fill, null, geo);
                    }
                }
            }
        }

        /// <summary>ホバー中のキー(ツールチップ表示用)。ジェスチャ中は更新しない。</summary>
        public KeyRef? HoverKey { get; private set; }

        private void DrawHoverLabel(DrawingContext context, CurveEditorState s, Rect b)
        {
            if (HoverKey is not KeyRef r || !s.TryGetKey(r, out CurveKey k)) { return; }
            IBrush? label = LabelBrush;
            IBrush? bg = Background;
            if (label == null) { return; }
            (double x, double y) = s.KeyToPixel(r.Curve, k);
            string text = string.Format(CultureInfo.InvariantCulture, "{0}  {1:0.###}", s.Time.FormatTick(k.Tick), k.Value);
            var ft = new FormattedText(text, CultureInfo.InvariantCulture, FlowDirection.LeftToRight, new Typeface(FontFamily), FontSize > 0 ? FontSize : 10, label);
            double px = Math.Min(x + 10, b.Width - ft.Width - 6);
            double py = Math.Max(2, y - ft.Height - 10);
            var box = new Rect(px - 3, py - 1, ft.Width + 6, ft.Height + 2);
            if (bg != null) { context.FillRectangle(bg, box); }
            if (GridBrush != null) { context.DrawRectangle(new Pen(GridBrush, 1), box); }
            context.DrawText(ft, new Point(px, py));
        }

        // 変形ボックス: 選択の外接矩形(破線)+ 辺と角のつまみ(四角)。
        private void DrawTransformBox(DrawingContext context, CurveEditorState s)
        {
            if (s.TransformBox is not { } box) { return; }
            IBrush? brush = HandleBrush ?? SelectedKeyBrush;
            if (brush == null) { return; }
            var pen = new Pen(brush, 1, new DashStyle(new double[] { 3, 3 }, 0));
            context.DrawRectangle(pen, new Rect(box.X0, box.Y0, Math.Max(0, box.X1 - box.X0), Math.Max(0, box.Y1 - box.Y0)));
            double h = s.TransformHandleSize * 0.5;
            IBrush fill = Background ?? Brushes.Transparent;
            var solid = new Pen(brush, 1);
            foreach (TransformBoxHandle handle in CurveEditorState.AllTransformHandles)
            {
                (double hx, double hy) = CurveEditorState.TransformHandlePosition(box, handle);
                var r = new Rect(hx - h, hy - h, h * 2, h * 2);
                context.FillRectangle(fill, r);
                context.DrawRectangle(solid, r);
            }
        }

        private void DrawSelectionBox(DrawingContext context, CurveEditorState s)
        {
            if (s.SelectionBox is not var (x0, y0, x1, y1)) { return; }
            IBrush? brush = SelectionBoxBrush;
            if (brush == null) { return; }
            var rect = new Rect(x0, y0, Math.Max(0, x1 - x0), Math.Max(0, y1 - y0));
            context.FillRectangle(brush, rect);
            context.DrawRectangle(new Pen(brush, 1), rect);
        }

        private void DrawPlayhead(DrawingContext context, CurveEditorState s, Rect b)
        {
            if (!IsPlayheadVisible || PlayheadBrush == null) { return; }
            double x = Math.Round(s.Time.TickToPixel(Playhead)) + 0.5;
            if (x < 0 || x > b.Width) { return; }
            context.DrawLine(new Pen(PlayheadBrush, 1), new Point(x, 0), new Point(x, b.Height));
        }

        // ---- 入力 ----

        private static EditModifiers ToMods(KeyModifiers m)
        {
            EditModifiers r = EditModifiers.None;
            if ((m & KeyModifiers.Shift) != 0) { r |= EditModifiers.Shift; }
            if ((m & KeyModifiers.Control) != 0) { r |= EditModifiers.Control; }
            if ((m & KeyModifiers.Alt) != 0) { r |= EditModifiers.Alt; }
            return r;
        }

        protected override void OnPointerWheelChanged(PointerWheelEventArgs e)
        {
            base.OnPointerWheelChanged(e);
            CurveEditorState? s = State;
            if (s == null) { return; }
            double delta = e.Delta.Y != 0 ? e.Delta.Y : e.Delta.X;
            if (delta == 0) { return; }
            Point p = e.GetPosition(this);
            bool shift = (e.KeyModifiers & KeyModifiers.Shift) != 0;
            bool ctrl = (e.KeyModifiers & KeyModifiers.Control) != 0;
            bool alt = (e.KeyModifiers & KeyModifiers.Alt) != 0;
            double factor = Math.Pow(_timeInput.WheelZoomFactor, delta);
            if (shift)
            {
                s.Time.Pan(-delta * _timeInput.WheelPanPixels);
            }
            else if (ctrl)
            {
                s.Time.ZoomAt(p.X, factor);
            }
            else if (alt)
            {
                s.Values.ZoomAt(p.Y, factor);
            }
            else
            {
                s.Time.ZoomAt(p.X, factor);
                s.Values.ZoomAt(p.Y, factor);
            }
            e.Handled = true;
        }

        protected override void OnPointerPressed(PointerPressedEventArgs e)
        {
            base.OnPointerPressed(e);
            CurveEditorState? s = State;
            if (s == null) { return; }
            Focus();
            PointerPointProperties props = e.GetCurrentPoint(this).Properties;
            Point p = e.GetPosition(this);
            bool alt = (e.KeyModifiers & KeyModifiers.Alt) != 0;
            if (props.IsMiddleButtonPressed || props.IsRightButtonPressed || (alt && props.IsLeftButtonPressed))
            {
                _panning = true;
                _panByRight = props.IsRightButtonPressed;
                _panMoved = 0;
                _panStartX = _panLastX = p.X;
                _panStartY = _panLastY = p.Y;
                BeginPanCursor();
                e.Pointer.Capture(this);
                e.Handled = true;
                return;
            }
            if (!props.IsLeftButtonPressed) { return; }
            if (e.ClickCount == 2)
            {
                CurveHit hit = s.HitTest(p.X, p.Y);
                if (hit.Kind == CurveHitKind.Curve)
                {
                    s.AddKeyOnCurve(hit.Curve, p.X);
                    e.Handled = true;
                    return;
                }
            }
            if (s.PointerDown(p.X, p.Y, ToMods(e.KeyModifiers)))
            {
                _gestureCaptured = true;
                PseudoClasses.Set(":dragging", true);
                e.Pointer.Capture(this);
                e.Handled = true;
            }
        }

        protected override void OnPointerMoved(PointerEventArgs e)
        {
            base.OnPointerMoved(e);
            CurveEditorState? s = State;
            if (s == null) { return; }
            Point p = e.GetPosition(this);
            _pointerX = p.X;
            if (_panning)
            {
                _panMoved += Math.Abs(p.X - _panLastX) + Math.Abs(p.Y - _panLastY);
                // 掴んだ内容がポインタに付いてくる向き: 横は範囲を逆方向へ、縦は ValueAxis.Pan の定義(正 = 内容が下へ)そのまま。
                s.Time.Pan(_panLastX - p.X);
                s.Values.Pan(p.Y - _panLastY);
                _panLastX = p.X;
                _panLastY = p.Y;
                e.Handled = true;
                return;
            }
            if (_gestureCaptured)
            {
                s.PointerMove(p.X, p.Y, ToMods(e.KeyModifiers));
                e.Handled = true;
                return;
            }
            // ホバー中のキー(ツールチップ)。
            CurveHit hit = s.HitTest(p.X, p.Y);
            KeyRef? hover = hit.Kind == CurveHitKind.Key ? hit.Key : null;
            if (hover != HoverKey)
            {
                HoverKey = hover;
                InvalidateVisual();
            }
        }

        protected override void OnPointerExited(PointerEventArgs e)
        {
            base.OnPointerExited(e);
            _pointerX = null;
            if (HoverKey != null)
            {
                HoverKey = null;
                InvalidateVisual();
            }
        }

        protected override void OnPointerReleased(PointerReleasedEventArgs e)
        {
            base.OnPointerReleased(e);
            CurveEditorState? s = State;
            if (_panning)
            {
                _panning = false;
                EndPanCursor();
                bool clickOnly = _panByRight && _panMoved < ContextMenuClickTolerance;
                _panByRight = false;
                ReleaseCapture(e.Pointer);
                e.Handled = true;
                if (clickOnly && s != null)
                {
                    ContextMenu menu = CreateContextMenu(_panStartX, _panStartY);
                    menu.Placement = PlacementMode.Pointer;
                    menu.Open(this);
                }
                return;
            }
            if (_gestureCaptured && s != null)
            {
                Point p = e.GetPosition(this);
                s.PointerUp(p.X, p.Y);
                EndGesture(e.Pointer);
                e.Handled = true;
            }
        }

        protected override void OnPointerCaptureLost(PointerCaptureLostEventArgs e)
        {
            base.OnPointerCaptureLost(e);
            if (_panning) { EndPanCursor(); }
            _panning = false;
            if (_gestureCaptured)
            {
                State?.Cancel();
                EndGesture(null);
            }
        }

        private void EndGesture(IPointer? pointer)
        {
            _gestureCaptured = false;
            PseudoClasses.Set(":dragging", false);
            ReleaseCapture(pointer);
        }

        private Cursor? _cursorBeforePan;

        private void BeginPanCursor()
        {
            _cursorBeforePan = Cursor;
            Cursor = new Cursor(StandardCursorType.Hand);
        }

        private void EndPanCursor()
        {
            Cursor = _cursorBeforePan;
            _cursorBeforePan = null;
        }

        private void ReleaseCapture(IPointer? pointer)
        {
            if (pointer != null && ReferenceEquals(pointer.Captured, this)) { pointer.Capture(null); }
        }

        /// <summary>
        /// 位置 (x,y) に応じたコンテキストメニュー。キーの上 = そのキー(未選択なら選択)を対象に削除/補間/タンジェント、
        /// カーブ線の上 = そのカーブへキー追加、空白 = トラック別「ここへキー追加」。共通 = 全選択・全体表示。
        /// </summary>
        public ContextMenu CreateContextMenu(double x, double y)
        {
            var menu = new ContextMenu();
            CurveEditorState? s = State;
            if (s == null) { return menu; }
            CurveHit hit = s.HitTest(x, y);
            var items = new List<object>();

            if (hit.Kind == CurveHitKind.Key || hit.Kind == CurveHitKind.InHandle || hit.Kind == CurveHitKind.OutHandle)
            {
                if (!s.IsSelected(hit.Key)) { s.Select(hit.Key); }
            }
            else if (hit.Kind == CurveHitKind.Curve)
            {
                int curve = hit.Curve;
                items.Add(new MenuItem { Header = $"Add Key on {s.Tracks[curve].Name}", Command = new Cmd(() => s.AddKeyOnCurve(curve, x)) });
            }
            else
            {
                var add = new MenuItem { Header = "Add Key Here" };
                for (int c = 0; c < s.Tracks.Count; c++)
                {
                    CurveEditorTrack t = s.Tracks[c];
                    if (!t.IsVisible || !t.IsEditable) { continue; }
                    int curve = c;
                    add.Items.Add(new MenuItem { Header = string.IsNullOrEmpty(t.Name) ? $"Curve {c}" : t.Name, Command = new Cmd(() => s.AddKeyAt(curve, x, y)) });
                }
                if (add.Items.Count == 1 && add.Items[0] is MenuItem only)
                {
                    add.Items.Clear();
                    only.Header = "Add Key Here";
                    items.Add(only);
                }
                else if (add.Items.Count > 1)
                {
                    items.Add(add);
                }
            }

            if (s.HasSelection)
            {
                int n = s.Selection.Count;
                items.Add(new MenuItem { Header = n > 1 ? $"Delete {n} Keys" : "Delete Key", Command = new Cmd(() => s.DeleteSelected()) });
                items.Add(new Separator());
                var interp = new MenuItem { Header = "Interpolation" };
                foreach (CurveInterpolation i in new[] { CurveInterpolation.Constant, CurveInterpolation.Linear, CurveInterpolation.Cubic })
                {
                    CurveInterpolation v = i;
                    interp.Items.Add(new MenuItem { Header = i.ToString(), Command = new Cmd(() => s.SetInterpolationOfSelected(v)) });
                }
                items.Add(interp);
                var tangent = new MenuItem { Header = "Tangents" };
                foreach ((TangentMode m, string label) in new[]
                {
                    (TangentMode.Auto, "Auto (monotone)"), (TangentMode.AutoSmooth, "Auto (smooth)"), (TangentMode.Flat, "Flat"),
                    (TangentMode.User, "User (linked)"), (TangentMode.Broken, "Broken"),
                })
                {
                    TangentMode v = m;
                    tangent.Items.Add(new MenuItem { Header = label, Command = new Cmd(() => s.SetTangentModeOfSelected(v)) });
                }
                tangent.Items.Add(new Separator());
                tangent.Items.Add(new MenuItem { Header = "Match to Primary Key", Command = new Cmd(() => s.MatchTangentsToPrimary()), IsEnabled = s.PrimaryKey != null && n > 1 });
                tangent.Items.Add(new MenuItem { Header = "Unify Broken Tangents", Command = new Cmd(() => s.UnifyTangentsOfSelected()) });
                if (s.CanWeightSelected)
                {
                    tangent.Items.Add(new MenuItem { Header = "Reset Weights", Command = new Cmd(() => s.ResetWeightsOfSelected()) });
                }
                items.Add(tangent);
                if (n > 1)
                {
                    var align = new MenuItem { Header = "Align" };
                    align.Items.Add(new MenuItem { Header = "Values to Min", Command = new Cmd(() => s.AlignSelectedValues(ValueAlignMode.Min)) });
                    align.Items.Add(new MenuItem { Header = "Values to Max", Command = new Cmd(() => s.AlignSelectedValues(ValueAlignMode.Max)) });
                    align.Items.Add(new MenuItem { Header = "Values to Average", Command = new Cmd(() => s.AlignSelectedValues(ValueAlignMode.Average)) });
                    align.Items.Add(new Separator());
                    align.Items.Add(new MenuItem { Header = "Times to Earliest", Command = new Cmd(() => s.AlignSelectedTimes(TimeAlignMode.Earliest)) });
                    align.Items.Add(new MenuItem { Header = "Times to Latest", Command = new Cmd(() => s.AlignSelectedTimes(TimeAlignMode.Latest)) });
                    items.Add(align);
                    var distribute = new MenuItem { Header = "Distribute" };
                    distribute.Items.Add(new MenuItem { Header = "Times Evenly", Command = new Cmd(() => s.DistributeSelectedTimes()) });
                    distribute.Items.Add(new MenuItem { Header = "Values Along Time", Command = new Cmd(() => s.DistributeSelectedValues()) });
                    items.Add(distribute);
                    var retime = new MenuItem { Header = "Retime" };
                    foreach ((double factor, string label) in new[] { (2.0, "×2 (slower)"), (0.5, "×0.5 (faster)") })
                    {
                        double f = factor;
                        retime.Items.Add(new MenuItem { Header = label, Command = new Cmd(() => s.RetimeSelected(f, RetimePivot.First)) });
                    }
                    items.Add(retime);
                }
                if (s.CanWeightSelected)
                {
                    bool weighted = s.SelectedWeightedState == true;
                    items.Add(new MenuItem
                    {
                        Header = "Weighted Tangents",
                        ToggleType = MenuItemToggleType.CheckBox,
                        IsChecked = weighted,
                        Command = new Cmd(() => s.SetWeightedOfSelected(!weighted)),
                    });
                }
            }
            if (items.Count > 0) { items.Add(new Separator()); }
            long insertAt = IsPlayheadVisible ? Playhead : s.Time.PixelToTickSnapped(x);
            items.Add(new MenuItem
            {
                Header = IsPlayheadVisible ? "Insert Key at Playhead" : "Insert Key Here",
                InputGesture = new KeyGesture(Key.Insert),
                Command = new Cmd(() => s.InsertKeysAtTick(insertAt)),
            });
            if (s.HasSelection)
            {
                items.Add(new MenuItem { Header = "Copy", InputGesture = new KeyGesture(Key.C, KeyModifiers.Control), Command = new Cmd(() => Clipboard = s.CopySelected()) });
                items.Add(new MenuItem { Header = "Cut", InputGesture = new KeyGesture(Key.X, KeyModifiers.Control), Command = new Cmd(() => Clipboard = s.CutSelected()) });
            }
            if (Clipboard != null && !Clipboard.IsEmpty)
            {
                long at = s.Time.PixelToTickSnapped(x);
                if (IsPlayheadVisible)
                {
                    items.Add(new MenuItem { Header = "Paste Here", Command = new Cmd(() => s.Paste(Clipboard!, at)) });
                    items.Add(new MenuItem { Header = "Paste at Playhead", InputGesture = new KeyGesture(Key.V, KeyModifiers.Control), Command = new Cmd(() => s.Paste(Clipboard!, Playhead)) });
                }
                else
                {
                    items.Add(new MenuItem { Header = "Paste Here", InputGesture = new KeyGesture(Key.V, KeyModifiers.Control), Command = new Cmd(() => s.Paste(Clipboard!, at)) });
                }
            }
            items.Add(new Separator());
            items.Add(new MenuItem { Header = "Select All", InputGesture = new KeyGesture(Key.A, KeyModifiers.Control), Command = new Cmd(() => s.SelectAll()) });
            items.Add(new MenuItem { Header = "Frame All", InputGesture = new KeyGesture(Key.Home), Command = new Cmd(() => s.FrameAll()) });
            if (s.HasSelection) { items.Add(new MenuItem { Header = "Frame Selection", InputGesture = new KeyGesture(Key.F), Command = new Cmd(() => s.FrameSelection()) }); }
            var normalized = new MenuItem { Header = "Normalized View", InputGesture = new KeyGesture(Key.N), ToggleType = MenuItemToggleType.CheckBox, IsChecked = s.IsNormalized };
            normalized.Command = new Cmd(() => s.IsNormalized = !s.IsNormalized);
            items.Add(normalized);
            menu.ItemsSource = items;
            return menu;
        }

        /// <summary>メニュー用の最小 ICommand(依存を増やさない)。</summary>
        private sealed class Cmd : System.Windows.Input.ICommand
        {
            private readonly Action _run;
            public Cmd(Action run) => _run = run;
            public event EventHandler? CanExecuteChanged { add { } remove { } }
            public bool CanExecute(object? parameter) => true;
            public void Execute(object? parameter) => _run();
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            base.OnKeyDown(e);
            CurveEditorState? s = State;
            if (s == null) { return; }
            bool ctrl = (e.KeyModifiers & KeyModifiers.Control) != 0;
            bool shift = (e.KeyModifiers & KeyModifiers.Shift) != 0;
            switch (e.Key)
            {
                case Key.Escape:
                    if (s.Gesture != CurveGesture.None)
                    {
                        s.Cancel();
                        EndGesture(null);
                    }
                    else
                    {
                        s.ClearSelection();
                    }
                    e.Handled = true;
                    break;
                case Key.Delete:
                case Key.Back:
                    if (s.HasSelection) { s.DeleteSelected(); e.Handled = true; }
                    break;
                case Key.Home:
                    s.FrameAll();
                    e.Handled = true;
                    break;
                case Key.F:
                    if (e.KeyModifiers == KeyModifiers.None) { s.FrameSelection(); e.Handled = true; }
                    break;
                case Key.A:
                    if (ctrl) { s.SelectAll(); e.Handled = true; }
                    break;
                case Key.C:
                    if (ctrl && s.HasSelection) { Clipboard = s.CopySelected(); e.Handled = true; }
                    break;
                case Key.X:
                    if (ctrl && s.HasSelection) { Clipboard = s.CutSelected(); e.Handled = true; }
                    break;
                case Key.V:
                    if (ctrl && Clipboard != null && !Clipboard.IsEmpty && ActionTick(s) is long pasteAt) { s.Paste(Clipboard, pasteAt); e.Handled = true; }
                    break;
                case Key.Insert:
                    if (ActionTick(s) is long insertTick) { s.InsertKeysAtTick(insertTick); e.Handled = true; }
                    break;
                case Key.D1:
                case Key.NumPad1:
                    if (s.HasSelection) { s.SetInterpolationOfSelected(CurveInterpolation.Constant); e.Handled = true; }
                    break;
                case Key.D2:
                case Key.NumPad2:
                    if (s.HasSelection) { s.SetInterpolationOfSelected(CurveInterpolation.Linear); e.Handled = true; }
                    break;
                case Key.D3:
                case Key.NumPad3:
                    if (s.HasSelection) { s.SetInterpolationOfSelected(CurveInterpolation.Cubic); e.Handled = true; }
                    break;
                case Key.Left:
                case Key.Right:
                    if (s.HasSelection)
                    {
                        long step = shift ? 10 : 1;
                        s.NudgeSelected(e.Key == Key.Left ? -step : step, 0);
                        e.Handled = true;
                    }
                    break;
                case Key.Up:
                case Key.Down:
                    if (s.HasSelection)
                    {
                        // 1 回 = 値軸グリッド 1 目盛り(Shift で 10 目盛り)。
                        double gridStep = s.ValueSnapStep ?? ValueGridStep(s);
                        double step = (shift ? 10 : 1) * gridStep;
                        s.NudgeSelected(0, e.Key == Key.Up ? step : -step);
                        e.Handled = true;
                    }
                    break;
                case Key.N:
                    if (e.KeyModifiers == KeyModifiers.None) { s.IsNormalized = !s.IsNormalized; e.Handled = true; }
                    break;
            }
        }

        /// <summary>キーのコピー/貼り付けに使うクリップボード(アプリ内で共有。OS クリップボードは使わない)。</summary>
        public static CurveClipboard? Clipboard { get; set; }

        /// <summary>値軸の現在の主目盛り刻み(ナッジの単位)。目盛りが無ければ 1。</summary>
        private static double ValueGridStep(CurveEditorState s)
        {
            List<ValueTick> ticks = s.Values.ComputeTicks(40);
            return ticks.Count >= 2 ? Math.Abs(ticks[1].Value - ticks[0].Value) : 1;
        }
    }
}
