using System;
using System.Collections.Generic;
using System.Globalization;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Documents;
using Avalonia.Controls.Metadata;
using Avalonia.Controls.Primitives;
using Avalonia.Data;
using Avalonia.Input;
using Avalonia.Media;
using Avalonia.Media.Immutable;
using ZenEditor.Controls.Curves;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Controls.Tracks
{
    /// <summary>
    /// トラック領域の描画 + 入力配線(薄い層)。編集ロジックは <see cref="TrackAreaState"/>、行の見出しは
    /// <see cref="TrackHeaderView"/> が同じ State を見て縦に揃う。時間軸はルーラ/カーブエディタと共有。要素を持たず自前描画。
    /// <para>
    /// 操作: 左ドラッグ = 項目移動 / 区間端リサイズ / 矩形選択(Ctrl = トグル、Shift = 加算)、ダブルクリック = キー行ならキー追加・
    /// 区間行なら区間追加、ホイール = 縦スクロール(Ctrl = 時間ズーム、Shift = 横スクロール)、中/右ドラッグ = 横スクロール + 縦スクロール、
    /// 右クリック(動かさず離す) = コンテキストメニュー(<see cref="CreateContextMenu"/>)。
    /// Esc = 取消/選択解除、Delete = 削除、Home = 全体表示、F = 選択を表示、Ctrl+A = 全選択、Ctrl+C/X/V = コピー/カット/再生ヘッドへ貼り付け
    /// (<see cref="Clipboard"/>)、Insert = 再生ヘッドへキー挿入、矢印 = ナッジ(Shift で ×10)、[ / ] = 区間の開始/終端を再生ヘッドへ詰める。
    /// </para>
    /// <para>擬似クラス: <c>:dragging</c>。色は StyledProperty、既定は <c>Themes/TrackAreaView.axaml</c>。</para>
    /// </summary>
    [PseudoClasses(":dragging")]
    public class TrackAreaView : Control
    {
        public static readonly StyledProperty<TrackAreaState?> StateProperty =
            AvaloniaProperty.Register<TrackAreaView, TrackAreaState?>(nameof(State));

        public static readonly StyledProperty<long> PlayheadProperty =
            AvaloniaProperty.Register<TrackAreaView, long>(nameof(Playhead), defaultBindingMode: BindingMode.TwoWay);

        public static readonly StyledProperty<bool> IsPlayheadVisibleProperty =
            AvaloniaProperty.Register<TrackAreaView, bool>(nameof(IsPlayheadVisible), true);

        public static readonly StyledProperty<IBrush?> BackgroundProperty =
            AvaloniaProperty.Register<TrackAreaView, IBrush?>(nameof(Background));

        public static readonly StyledProperty<IBrush?> RowAltBrushProperty =
            AvaloniaProperty.Register<TrackAreaView, IBrush?>(nameof(RowAltBrush));

        public static readonly StyledProperty<IBrush?> GroupRowBrushProperty =
            AvaloniaProperty.Register<TrackAreaView, IBrush?>(nameof(GroupRowBrush));

        public static readonly StyledProperty<IBrush?> SelectedRowBrushProperty =
            AvaloniaProperty.Register<TrackAreaView, IBrush?>(nameof(SelectedRowBrush));

        public static readonly StyledProperty<IBrush?> GridBrushProperty =
            AvaloniaProperty.Register<TrackAreaView, IBrush?>(nameof(GridBrush));

        public static readonly StyledProperty<IBrush?> LabelBrushProperty =
            AvaloniaProperty.Register<TrackAreaView, IBrush?>(nameof(LabelBrush));

        public static readonly StyledProperty<IBrush?> KeyBrushProperty =
            AvaloniaProperty.Register<TrackAreaView, IBrush?>(nameof(KeyBrush));

        public static readonly StyledProperty<IBrush?> SelectedKeyBrushProperty =
            AvaloniaProperty.Register<TrackAreaView, IBrush?>(nameof(SelectedKeyBrush));

        public static readonly StyledProperty<IBrush?> SelectionBoxBrushProperty =
            AvaloniaProperty.Register<TrackAreaView, IBrush?>(nameof(SelectionBoxBrush));

        public static readonly StyledProperty<IBrush?> PlayheadBrushProperty =
            AvaloniaProperty.Register<TrackAreaView, IBrush?>(nameof(PlayheadBrush));

        public static readonly StyledProperty<IBrush?> OutsideContentBrushProperty =
            AvaloniaProperty.Register<TrackAreaView, IBrush?>(nameof(OutsideContentBrush));

        /// <summary>区間の色(行の ColorIndex で引く。足りなければ巡回)。</summary>
        public static readonly StyledProperty<IReadOnlyList<IBrush>?> PaletteProperty =
            AvaloniaProperty.Register<TrackAreaView, IReadOnlyList<IBrush>?>(nameof(Palette));

        public static readonly StyledProperty<double> FontSizeProperty =
            TextElement.FontSizeProperty.AddOwner<TrackAreaView>();

        public static readonly StyledProperty<FontFamily> FontFamilyProperty =
            TextElement.FontFamilyProperty.AddOwner<TrackAreaView>();

        /// <summary>右ボタンをこの距離(px)未満しか動かさずに離したらコンテキストメニュー(それ以上はパン)。</summary>
        public const double ContextMenuClickTolerance = 4;

        /// <summary>アプリ内クリップボード(全トラック領域で共有)。</summary>
        public static TrackClipboard? Clipboard { get; set; }

        private readonly TimeViewportInput _timeInput = new();
        private TrackAreaState? _subscribed;
        private bool _panning, _panByRight;
        private double _panMoved, _panStartX, _panStartY, _panLastX, _panLastY;
        private bool _gestureCaptured;
        private Cursor? _cursorBeforePan;
        private TrackHit _hover = TrackHit.None;

        static TrackAreaView()
        {
            AffectsRender<TrackAreaView>(StateProperty, PlayheadProperty, IsPlayheadVisibleProperty, BackgroundProperty, RowAltBrushProperty,
                GroupRowBrushProperty, SelectedRowBrushProperty, GridBrushProperty, LabelBrushProperty, KeyBrushProperty, SelectedKeyBrushProperty,
                SelectionBoxBrushProperty, PlayheadBrushProperty, OutsideContentBrushProperty, PaletteProperty, FontSizeProperty, FontFamilyProperty);
            StateProperty.Changed.AddClassHandler<TrackAreaView>((v, e) => v.OnStateChanged(e));
            FocusableProperty.OverrideDefaultValue<TrackAreaView>(true);
        }

        public TrackAreaView()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
            ClipToBounds = true;
        }

        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(TrackAreaView), nameof(TrackAreaView));

        public TrackAreaState? State { get => GetValue(StateProperty); set => SetValue(StateProperty, value); }
        public long Playhead { get => GetValue(PlayheadProperty); set => SetValue(PlayheadProperty, value); }
        public bool IsPlayheadVisible { get => GetValue(IsPlayheadVisibleProperty); set => SetValue(IsPlayheadVisibleProperty, value); }
        public IBrush? Background { get => GetValue(BackgroundProperty); set => SetValue(BackgroundProperty, value); }
        public IBrush? RowAltBrush { get => GetValue(RowAltBrushProperty); set => SetValue(RowAltBrushProperty, value); }
        public IBrush? GroupRowBrush { get => GetValue(GroupRowBrushProperty); set => SetValue(GroupRowBrushProperty, value); }
        public IBrush? SelectedRowBrush { get => GetValue(SelectedRowBrushProperty); set => SetValue(SelectedRowBrushProperty, value); }
        public IBrush? GridBrush { get => GetValue(GridBrushProperty); set => SetValue(GridBrushProperty, value); }
        public IBrush? LabelBrush { get => GetValue(LabelBrushProperty); set => SetValue(LabelBrushProperty, value); }
        public IBrush? KeyBrush { get => GetValue(KeyBrushProperty); set => SetValue(KeyBrushProperty, value); }
        public IBrush? SelectedKeyBrush { get => GetValue(SelectedKeyBrushProperty); set => SetValue(SelectedKeyBrushProperty, value); }
        public IBrush? SelectionBoxBrush { get => GetValue(SelectionBoxBrushProperty); set => SetValue(SelectionBoxBrushProperty, value); }
        public IBrush? PlayheadBrush { get => GetValue(PlayheadBrushProperty); set => SetValue(PlayheadBrushProperty, value); }
        public IBrush? OutsideContentBrush { get => GetValue(OutsideContentBrushProperty); set => SetValue(OutsideContentBrushProperty, value); }
        public IReadOnlyList<IBrush>? Palette { get => GetValue(PaletteProperty); set => SetValue(PaletteProperty, value); }
        public double FontSize { get => GetValue(FontSizeProperty); set => SetValue(FontSizeProperty, value); }
        public FontFamily FontFamily { get => GetValue(FontFamilyProperty); set => SetValue(FontFamilyProperty, value); }

        /// <summary>ポインタ下の項目(ツールチップ用)。</summary>
        public TrackHit Hover => _hover;

        /// <summary>ホイール 1 ノッチの縦スクロール量(px)。</summary>
        public double WheelScrollPixels { get; set; } = 48;

        // ---- 状態購読 ----

        private void OnStateChanged(AvaloniaPropertyChangedEventArgs e)
        {
            if (_subscribed != null) { _subscribed.Invalidated -= OnStateInvalidated; }
            _subscribed = e.NewValue as TrackAreaState;
            if (_subscribed != null)
            {
                _subscribed.Invalidated += OnStateInvalidated;
                PushSize(Bounds.Size);
            }
        }

        private void OnStateInvalidated() => InvalidateVisual();

        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            if (Palette == null) { SetCurrentValue(PaletteProperty, TrackPalette.Resolve(this)); }
        }

        protected override void OnSizeChanged(SizeChangedEventArgs e)
        {
            base.OnSizeChanged(e);
            PushSize(e.NewSize);
        }

        private void PushSize(Size size)
        {
            TrackAreaState? s = State;
            if (s == null) { return; }
            if (size.Width > 0) { s.Time.PixelWidth = size.Width; }
            if (size.Height > 0) { s.PixelHeight = size.Height; }
        }

        // ---- 描画 ----

        public override void Render(DrawingContext context)
        {
            Rect b = new(Bounds.Size);
            if (Background != null) { context.FillRectangle(Background, b); }
            TrackAreaState? s = State;
            if (s == null || b.Width <= 0 || b.Height <= 0) { return; }

            DrawRows(context, s, b);
            DrawGrid(context, s, b);
            DrawOutside(context, s, b);
            DrawItems(context, s, b);
            DrawSelectionBox(context, s);
            DrawHoverLabel(context, s, b);
            DrawPlayhead(context, s, b);
        }

        private void DrawRows(DrawingContext context, TrackAreaState s, Rect b)
        {
            IBrush? alt = RowAltBrush, group = GroupRowBrush, selected = SelectedRowBrush;
            var sep = GridBrush != null ? new Pen(GridBrush, 1) : null;
            int i = 0;
            foreach (TrackRowLayout l in s.VisibleRows)
            {
                double y = l.Y - s.VerticalOffset;
                if (y + l.Height < 0 || y > b.Height) { i++; continue; }
                var r = new Rect(0, y, b.Width, l.Height);
                bool isGroup = l.Row.Keys == null && l.Row.Sections == null;
                if (isGroup && group != null) { context.FillRectangle(group, r); }
                else if (!isGroup)
                {
                    // レーン: トラック色をごく薄く敷く(UE の帯)。偶奇の縞はその上に重ねない。
                    IBrush lane = TrackPalette.WithOpacity(TrackPalette.Pick(Palette, l.Row.ColorIndex, Brushes.White), 0.06);
                    context.FillRectangle(lane, r);
                }
                if (s.IsRowSelected(l.Row) && selected != null) { context.FillRectangle(selected, r); }
                if (sep != null) { context.DrawLine(sep, new Point(0, y + l.Height - 0.5), new Point(b.Width, y + l.Height - 0.5)); }
                i++;
            }
        }

        private void DrawGrid(DrawingContext context, TrackAreaState s, Rect b)
        {
            if (GridBrush == null) { return; }
            var pen = new Pen(GridBrush, 1);
            RulerTicks tt = s.Time.ComputeRulerTicks(64, 6);
            foreach (RulerTick t in tt.Major)
            {
                double x = Math.Round(t.X) + 0.5;
                context.DrawLine(pen, new Point(x, 0), new Point(x, b.Height));
            }
        }

        private void DrawOutside(DrawingContext context, TrackAreaState s, Rect b)
        {
            IBrush? brush = OutsideContentBrush;
            if (brush == null) { return; }
            if (s.Time.ContentStart is long cs)
            {
                double x = s.Time.TickToPixel(cs);
                if (x > 0) { context.FillRectangle(brush, new Rect(0, 0, Math.Min(x, b.Width), b.Height)); }
            }
            if (s.Time.ContentEnd is long ce)
            {
                double x = s.Time.TickToPixel(ce);
                if (x < b.Width) { context.FillRectangle(brush, new Rect(Math.Max(0, x), 0, b.Width - Math.Max(0, x), b.Height)); }
            }
        }

        private void DrawItems(DrawingContext context, TrackAreaState s, Rect b)
        {
            IBrush key = KeyBrush ?? Brushes.White;
            IBrush selectedKey = SelectedKeyBrush ?? Brushes.Orange;
            IBrush? label = LabelBrush;
            Typeface typeface = new(FontFamily, FontStyle.Normal, FontWeight.SemiBold);
            double fontSize = FontSize > 0 ? FontSize : 10;
            double r = Math.Max(3.5, s.KeyHitRadius - 0.5);
            var outline = new Pen(key, 1);
            var keyEdge = new Pen(new ImmutableSolidColorBrush(Color.FromArgb(160, 0, 0, 0)), 1);
            var selectedOutline = new Pen(new ImmutableSolidColorBrush(Colors.White), 1.5);
            var sectionEdge = new Pen(new ImmutableSolidColorBrush(Color.FromArgb(120, 0, 0, 0)), 1);

            foreach (TrackRowLayout l in s.VisibleRows)
            {
                double y = l.Y - s.VerticalOffset;
                if (y + l.Height < 0 || y > b.Height) { continue; }
                TrackRow row = l.Row;
                double cy = y + l.Height / 2;
                double opacity = row.IsMuted ? 0.4 : 1;
                using DrawingContext.PushedState muted = row.IsMuted ? context.PushOpacity(opacity) : default;

                if (row.Sections != null)
                {
                    IBrush fill = TrackPalette.Pick(Palette, row.ColorIndex, selectedKey);
                    IBrush body = TrackPalette.WithOpacity(fill, 0.82);
                    IBrush edgeLight = TrackPalette.WithOpacity(Brushes.White, 0.35);
                    double top = y + 2, h = Math.Max(2, l.Height - 4);
                    foreach (TrackSection sec in row.Sections.Sections)
                    {
                        double x0 = s.Time.TickToPixel(sec.Start), x1 = s.Time.TickToPixel(sec.End);
                        if (x1 < 0 || x0 > b.Width) { continue; }
                        var rect = new Rect(x0, top, Math.Max(2, x1 - x0), h);
                        bool sel = s.IsSelected(new TrackItemRef(row, TrackItemKind.Section, sec.Id));
                        context.DrawRectangle(body, sel ? selectedOutline : sectionEdge, rect, 3, 3);
                        // 左端のハイライト(クリップの頭)。
                        context.FillRectangle(edgeLight, new Rect(rect.X + 1, rect.Y + 1, 2, rect.Height - 2), 1);
                        if (!string.IsNullOrEmpty(sec.Label) && rect.Width > 16)
                        {
                            using (context.PushClip(rect.Deflate(new Thickness(4, 0))))
                            {
                                var ft = new FormattedText(sec.Label, CultureInfo.InvariantCulture, FlowDirection.LeftToRight, typeface, fontSize, Brushes.White);
                                context.DrawText(ft, new Point(rect.X + 7, cy - ft.Height / 2));
                            }
                        }
                    }
                }

                if (row.Keys != null)
                {
                    foreach (TrackKey k in row.Keys.Keys)
                    {
                        double x = s.Time.TickToPixel(k.Tick);
                        if (x < -r || x > b.Width + r) { continue; }
                        bool sel = s.IsSelected(new TrackItemRef(row, TrackItemKind.Key, k.Id));
                        DrawDiamond(context, x, cy, r, sel ? selectedKey : key, sel ? selectedOutline : keyEdge);
                    }
                }
                else if (row.ShowsSummaryKeys)
                {
                    foreach (long t in s.SummaryTicks(row))
                    {
                        double x = s.Time.TickToPixel(t);
                        if (x < -r || x > b.Width + r) { continue; }
                        bool sel = s.IsSelected(new TrackItemRef(row, TrackItemKind.SummaryKey, t));
                        DrawDiamond(context, x, cy, r - 0.5, sel ? selectedKey : TrackPalette.WithOpacity(key, 0.25), sel ? selectedOutline : outline);
                    }
                }
            }
        }

        private static void DrawDiamond(DrawingContext context, double x, double y, double r, IBrush? fill, IPen? stroke)
        {
            var g = new StreamGeometry();
            using (StreamGeometryContext c = g.Open())
            {
                c.BeginFigure(new Point(x, y - r), fill != null);
                c.LineTo(new Point(x + r, y));
                c.LineTo(new Point(x, y + r));
                c.LineTo(new Point(x - r, y));
                c.EndFigure(true);
            }
            context.DrawGeometry(fill, stroke, g);
        }

        private void DrawSelectionBox(DrawingContext context, TrackAreaState s)
        {
            if (s.SelectionBox is not (double x0, double y0, double x1, double y1)) { return; }
            IBrush? brush = SelectionBoxBrush;
            if (brush == null) { return; }
            var rect = new Rect(new Point(x0, y0), new Point(x1, y1));
            context.DrawRectangle(TrackPalette.WithOpacity(brush, 0.35), new Pen(brush, 1), rect);
        }

        private void DrawHoverLabel(DrawingContext context, TrackAreaState s, Rect b)
        {
            if (_hover.IsNone || _hover.Kind == TrackHitKind.Row || LabelBrush == null || s.Gesture != TrackGesture.None) { return; }
            string text;
            if (_hover.IsSection && _hover.Row!.Sections!.TryGetSection((uint)_hover.Id, out TrackSection sec))
            {
                text = $"{(string.IsNullOrEmpty(sec.Label) ? "Section" : sec.Label)}  {s.Time.FormatTick(sec.Start)} – {s.Time.FormatTick(sec.End)}";
            }
            else
            {
                text = s.Time.FormatTick(_hover.Tick);
            }
            var ft = new FormattedText(text, CultureInfo.InvariantCulture, FlowDirection.LeftToRight, new Typeface(FontFamily), FontSize > 0 ? FontSize : 10, LabelBrush);
            double? cy = s.RowCenterY(_hover.Row!);
            if (!cy.HasValue) { return; }
            double x = Math.Clamp(s.Time.TickToPixel(_hover.Tick) + 10, 0, Math.Max(0, b.Width - ft.Width - 8));
            double y = Math.Clamp(cy.Value - ft.Height - 12, 0, Math.Max(0, b.Height - ft.Height - 4));
            var back = new Rect(x - 4, y - 2, ft.Width + 8, ft.Height + 4);
            context.FillRectangle(Background ?? Brushes.Black, back);
            context.DrawRectangle(null, new Pen(LabelBrush, 1), back);
            context.DrawText(ft, new Point(x, y));
        }

        private void DrawPlayhead(DrawingContext context, TrackAreaState s, Rect b)
        {
            if (!IsPlayheadVisible || PlayheadBrush == null) { return; }
            double x = Math.Round(s.Time.TickToPixel(Playhead)) + 0.5;
            if (x < 0 || x > b.Width) { return; }
            context.DrawLine(new Pen(TrackPalette.WithOpacity(PlayheadBrush, 0.25), 3), new Point(x, 0), new Point(x, b.Height));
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
            TrackAreaState? s = State;
            if (s == null) { return; }
            double delta = e.Delta.Y != 0 ? e.Delta.Y : e.Delta.X;
            if (delta == 0) { return; }
            bool shift = (e.KeyModifiers & KeyModifiers.Shift) != 0;
            bool ctrl = (e.KeyModifiers & KeyModifiers.Control) != 0;
            if (shift) { s.Time.Pan(-delta * _timeInput.WheelPanPixels); }
            else if (ctrl) { s.Time.ZoomAt(e.GetPosition(this).X, Math.Pow(_timeInput.WheelZoomFactor, delta)); }
            else { s.ScrollBy(-delta * WheelScrollPixels); }
            e.Handled = true;
        }

        protected override void OnPointerPressed(PointerPressedEventArgs e)
        {
            base.OnPointerPressed(e);
            TrackAreaState? s = State;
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
                _cursorBeforePan = Cursor;
                Cursor = new Cursor(StandardCursorType.Hand);
                e.Pointer.Capture(this);
                e.Handled = true;
                return;
            }
            if (!props.IsLeftButtonPressed) { return; }
            if (e.ClickCount == 2)
            {
                TrackHit hit = s.HitTest(p.X, p.Y);
                if (hit.Kind == TrackHitKind.Row && hit.Row != null)
                {
                    long tick = s.Time.PixelToTickSnapped(p.X);
                    if (hit.Row.Keys != null || hit.Row.ShowsSummaryKeys) { s.AddKey(hit.Row, tick); }
                    else if (hit.Row.Sections != null) { s.AddSection(hit.Row, tick); }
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
            TrackAreaState? s = State;
            if (s == null) { return; }
            Point p = e.GetPosition(this);
            if (_panning)
            {
                _panMoved += Math.Abs(p.X - _panLastX) + Math.Abs(p.Y - _panLastY);
                s.Time.Pan(_panLastX - p.X);
                s.ScrollBy(_panLastY - p.Y);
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
            TrackHit hit = s.HitTest(p.X, p.Y);
            if (hit != _hover)
            {
                _hover = hit;
                Cursor = hit.Kind is TrackHitKind.SectionStart or TrackHitKind.SectionEnd ? new Cursor(StandardCursorType.SizeWestEast) : Cursor.Default;
                InvalidateVisual();
            }
        }

        protected override void OnPointerExited(PointerEventArgs e)
        {
            base.OnPointerExited(e);
            if (!_hover.IsNone)
            {
                _hover = TrackHit.None;
                if (!_panning) { Cursor = Cursor.Default; }
                InvalidateVisual();
            }
        }

        protected override void OnPointerReleased(PointerReleasedEventArgs e)
        {
            base.OnPointerReleased(e);
            TrackAreaState? s = State;
            if (_panning)
            {
                _panning = false;
                Cursor = _cursorBeforePan;
                _cursorBeforePan = null;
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
            if (_panning) { Cursor = _cursorBeforePan; _cursorBeforePan = null; }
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

        private void ReleaseCapture(IPointer? pointer)
        {
            if (pointer != null && ReferenceEquals(pointer.Captured, this)) { pointer.Capture(null); }
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            base.OnKeyDown(e);
            TrackAreaState? s = State;
            if (s == null) { return; }
            bool ctrl = (e.KeyModifiers & KeyModifiers.Control) != 0;
            bool shift = (e.KeyModifiers & KeyModifiers.Shift) != 0;
            switch (e.Key)
            {
                case Key.Escape:
                    if (s.Gesture != TrackGesture.None) { s.Cancel(); EndGesture(null); }
                    else { s.ClearSelection(); }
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
                    if (ctrl && Clipboard != null && !Clipboard.IsEmpty) { s.Paste(Clipboard, Playhead); e.Handled = true; }
                    break;
                case Key.Insert:
                    s.InsertKeysAtTick(Playhead);
                    e.Handled = true;
                    break;
                case Key.Left:
                case Key.Right:
                    if (s.HasSelection)
                    {
                        long step = shift ? 10 : 1;
                        s.NudgeSelected(e.Key == Key.Left ? -step : step);
                        e.Handled = true;
                    }
                    break;
                case Key.OemOpenBrackets:
                    if (s.HasSelection) { s.TrimSelectedSectionsTo(Playhead, trimStart: true); e.Handled = true; }
                    break;
                case Key.OemCloseBrackets:
                    if (s.HasSelection) { s.TrimSelectedSectionsTo(Playhead, trimStart: false); e.Handled = true; }
                    break;
            }
        }

        /// <summary>
        /// 位置 (x,y) に応じたコンテキストメニュー。項目の上 = それを対象(未選択なら選択)に削除/分割/詰め、
        /// 行の空白 = キー追加 / 区間追加。共通 = 再生ヘッドへ挿入、コピー/貼り付け、全選択、全体表示、展開/折りたたみ。
        /// </summary>
        public ContextMenu CreateContextMenu(double x, double y)
        {
            var menu = new ContextMenu();
            TrackAreaState? s = State;
            if (s == null) { return menu; }
            TrackHit hit = s.HitTest(x, y);
            var items = new List<object>();
            long here = s.Time.PixelToTickSnapped(x);

            if (hit.IsItem)
            {
                var r = new TrackItemRef(hit.Row!, hit.Kind switch
                {
                    TrackHitKind.Key => TrackItemKind.Key,
                    TrackHitKind.SummaryKey => TrackItemKind.SummaryKey,
                    _ => TrackItemKind.Section,
                }, hit.Id);
                if (!s.IsSelected(r)) { s.Select(r); }
            }
            else if (hit.Kind == TrackHitKind.Row && hit.Row != null && !hit.Row.IsLocked)
            {
                TrackRow row = hit.Row;
                if (row.Keys != null || row.ShowsSummaryKeys) { items.Add(new MenuItem { Header = "Add Key Here", Command = new Cmd(() => s.AddKey(row, here)) }); }
                if (row.Sections != null) { items.Add(new MenuItem { Header = "Add Section Here", Command = new Cmd(() => s.AddSection(row, here)) }); }
            }

            if (s.HasSelection)
            {
                int n = s.Selection.Count;
                items.Add(new MenuItem { Header = n > 1 ? $"Delete {n} Items" : "Delete", InputGesture = new KeyGesture(Key.Delete), Command = new Cmd(() => s.DeleteSelected()) });
                bool anySection = false;
                foreach (TrackItemRef r in s.Selection) { if (r.Kind == TrackItemKind.Section) { anySection = true; break; } }
                if (anySection)
                {
                    items.Add(new MenuItem { Header = "Split at Playhead", Command = new Cmd(() => s.SplitSelectedSectionsAt(Playhead)) });
                    items.Add(new MenuItem { Header = "Trim Start to Playhead", InputGesture = new KeyGesture(Key.OemOpenBrackets), Command = new Cmd(() => s.TrimSelectedSectionsTo(Playhead, true)) });
                    items.Add(new MenuItem { Header = "Trim End to Playhead", InputGesture = new KeyGesture(Key.OemCloseBrackets), Command = new Cmd(() => s.TrimSelectedSectionsTo(Playhead, false)) });
                }
            }
            if (items.Count > 0) { items.Add(new Separator()); }
            items.Add(new MenuItem { Header = "Insert Key at Playhead", InputGesture = new KeyGesture(Key.Insert), Command = new Cmd(() => s.InsertKeysAtTick(Playhead)) });
            if (s.HasSelection)
            {
                items.Add(new MenuItem { Header = "Copy", InputGesture = new KeyGesture(Key.C, KeyModifiers.Control), Command = new Cmd(() => Clipboard = s.CopySelected()) });
                items.Add(new MenuItem { Header = "Cut", InputGesture = new KeyGesture(Key.X, KeyModifiers.Control), Command = new Cmd(() => Clipboard = s.CutSelected()) });
            }
            if (Clipboard != null && !Clipboard.IsEmpty)
            {
                TrackRow? target = hit.Row;
                items.Add(new MenuItem { Header = "Paste Here", Command = new Cmd(() => s.Paste(Clipboard!, here, target)) });
                items.Add(new MenuItem { Header = "Paste at Playhead", InputGesture = new KeyGesture(Key.V, KeyModifiers.Control), Command = new Cmd(() => s.Paste(Clipboard!, Playhead)) });
            }
            items.Add(new Separator());
            items.Add(new MenuItem { Header = "Select All", InputGesture = new KeyGesture(Key.A, KeyModifiers.Control), Command = new Cmd(() => s.SelectAll()) });
            items.Add(new MenuItem { Header = "Frame All", InputGesture = new KeyGesture(Key.Home), Command = new Cmd(() => s.FrameAll()) });
            if (s.HasSelection) { items.Add(new MenuItem { Header = "Frame Selection", InputGesture = new KeyGesture(Key.F), Command = new Cmd(() => s.FrameSelection()) }); }
            items.Add(new Separator());
            items.Add(new MenuItem { Header = "Expand All", Command = new Cmd(() => s.ExpandAll()) });
            items.Add(new MenuItem { Header = "Collapse All", Command = new Cmd(() => s.CollapseAll()) });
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
    }

    /// <summary>行の色(ColorIndex → ブラシ)の共通解決。TrackAreaView と TrackHeaderView で同じ色になる。</summary>
    internal static class TrackPalette
    {
        public static IReadOnlyList<IBrush>? Resolve(Control host)
        {
            var list = new List<IBrush>();
            foreach (string key in new[] { "ZenControlsAxisXBrush", "ZenControlsAxisYBrush", "ZenControlsAxisZBrush", "ZenControlsAxisWBrush", "ZenControlsAccentBrush" })
            {
                if (host.TryFindResource(key, out object? res) && res is IBrush brush) { list.Add(brush); }
            }
            return list.Count > 0 ? list : null;
        }

        public static IBrush Pick(IReadOnlyList<IBrush>? palette, int colorIndex, IBrush fallback)
        {
            if (palette == null || palette.Count == 0 || colorIndex < 0) { return fallback; }
            return palette[colorIndex % palette.Count];
        }

        public static IBrush WithOpacity(IBrush brush, double opacity)
        {
            if (brush is ISolidColorBrush solid)
            {
                Color c = solid.Color;
                return new ImmutableSolidColorBrush(Color.FromArgb((byte)Math.Round(c.A * opacity), c.R, c.G, c.B));
            }
            return brush;
        }
    }
}
