using System;
using System.Globalization;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Documents;
using Avalonia.Controls.Metadata;
using Avalonia.Data;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;

namespace ZenEditor.Controls.Timeline
{
    /// <summary><see cref="TimeRuler.PlayheadChanged"/> の引数(ユーザー操作による移動)。</summary>
    public sealed class PlayheadChangedEventArgs : RoutedEventArgs
    {
        public PlayheadChangedEventArgs(RoutedEvent routedEvent, long oldTick, long newTick) : base(routedEvent)
        {
            OldTick = oldTick;
            NewTick = newTick;
        }

        public long OldTick { get; }
        public long NewTick { get; }
    }

    /// <summary>
    /// 時間軸の目盛り帯(ルーラ)。<see cref="Viewport"/> の可視範囲を主/副目盛りとラベルで描き、
    /// 再生ヘッドの位置を示す。自前描画(要素を持たない)なので目盛り本数に対して軽い。
    /// <para>
    /// 操作: 左ドラッグ = 再生ヘッドのスクラブ(<see cref="Playhead"/> を <see cref="TimeViewport.SnapMode"/> で丸めて更新、
    /// <see cref="PlayheadChanged"/> はユーザー操作でだけ発火)。ホイール = ズーム、Shift+ホイール = 横スクロール、
    /// 中/右ドラッグ = 横スクロール(<see cref="TimeViewportInput"/>)。1 スクラブは <see cref="ScrubStarted"/>/<see cref="ScrubEnded"/> で括る。
    /// </para>
    /// <para>
    /// 色は StyledProperty(<see cref="Background"/>/<see cref="TickBrush"/>/<see cref="LabelBrush"/>/<see cref="PlayheadBrush"/>/
    /// <see cref="OutsideContentBrush"/>)で、既定値は <c>Themes/TimeRuler.axaml</c> が ZenControls* リソースから引く。
    /// 擬似クラス: <c>:scrubbing</c>。
    /// </para>
    /// </summary>
    [PseudoClasses(":scrubbing")]
    public class TimeRuler : Control
    {
        public static readonly StyledProperty<TimeViewport?> ViewportProperty =
            AvaloniaProperty.Register<TimeRuler, TimeViewport?>(nameof(Viewport));

        public static readonly StyledProperty<long> PlayheadProperty =
            AvaloniaProperty.Register<TimeRuler, long>(nameof(Playhead), defaultBindingMode: BindingMode.TwoWay);

        public static readonly StyledProperty<bool> IsPlayheadVisibleProperty =
            AvaloniaProperty.Register<TimeRuler, bool>(nameof(IsPlayheadVisible), true);

        /// <summary>左ドラッグで再生ヘッドを動かせるか。</summary>
        public static readonly StyledProperty<bool> IsScrubEnabledProperty =
            AvaloniaProperty.Register<TimeRuler, bool>(nameof(IsScrubEnabled), true);

        /// <summary>主目盛りラベルの最小間隔(px)。小さいほど刻みが細かくなる。</summary>
        public static readonly StyledProperty<double> MinLabelSpacingProperty =
            AvaloniaProperty.Register<TimeRuler, double>(nameof(MinLabelSpacing), 64);

        public static readonly StyledProperty<IBrush?> BackgroundProperty =
            AvaloniaProperty.Register<TimeRuler, IBrush?>(nameof(Background));

        public static readonly StyledProperty<IBrush?> TickBrushProperty =
            AvaloniaProperty.Register<TimeRuler, IBrush?>(nameof(TickBrush));

        public static readonly StyledProperty<IBrush?> LabelBrushProperty =
            AvaloniaProperty.Register<TimeRuler, IBrush?>(nameof(LabelBrush));

        public static readonly StyledProperty<IBrush?> PlayheadBrushProperty =
            AvaloniaProperty.Register<TimeRuler, IBrush?>(nameof(PlayheadBrush));

        /// <summary><see cref="TimeViewport.ContentStart"/>/<see cref="TimeViewport.ContentEnd"/> の外側に重ねる網掛け。null なら描かない。</summary>
        public static readonly StyledProperty<IBrush?> OutsideContentBrushProperty =
            AvaloniaProperty.Register<TimeRuler, IBrush?>(nameof(OutsideContentBrush));

        /// <summary>内容区間の開始 / 終了に置く括弧の色(null なら描かない)。</summary>
        public static readonly StyledProperty<IBrush?> RangeStartBrushProperty =
            AvaloniaProperty.Register<TimeRuler, IBrush?>(nameof(RangeStartBrush));

        public static readonly StyledProperty<IBrush?> RangeEndBrushProperty =
            AvaloniaProperty.Register<TimeRuler, IBrush?>(nameof(RangeEndBrush));

        /// <summary>再生ヘッドの頭に現在時刻のラベルを付けるか。</summary>
        public static readonly StyledProperty<bool> ShowsPlayheadLabelProperty =
            AvaloniaProperty.Register<TimeRuler, bool>(nameof(ShowsPlayheadLabel), true);

        /// <summary>内容区間の括弧を左ドラッグで動かせるか(ワークエリアの編集)。</summary>
        public static readonly StyledProperty<bool> IsRangeEditableProperty =
            AvaloniaProperty.Register<TimeRuler, bool>(nameof(IsRangeEditable), true);

        /// <summary>目印(マーク)の tick 列。null / 空 = 無し。</summary>
        public static readonly StyledProperty<IReadOnlyList<long>?> MarkedTicksProperty =
            AvaloniaProperty.Register<TimeRuler, IReadOnlyList<long>?>(nameof(MarkedTicks));

        public static readonly StyledProperty<IBrush?> MarkBrushProperty =
            AvaloniaProperty.Register<TimeRuler, IBrush?>(nameof(MarkBrush));

        /// <summary>括弧のドラッグが終わり、内容区間が変わった(ユーザー操作のみ)。</summary>
        public static readonly RoutedEvent<RoutedEventArgs> ContentRangeChangedEvent =
            RoutedEvent.Register<TimeRuler, RoutedEventArgs>(nameof(ContentRangeChanged), RoutingStrategies.Bubble);

        private const double RangeHitWidth = 6;
        private int _rangeDrag; // 0 = なし / 1 = 開始 / 2 = 終了
        private long _rangeOther;

        public static readonly StyledProperty<double> FontSizeProperty =
            TextElement.FontSizeProperty.AddOwner<TimeRuler>();

        public static readonly StyledProperty<FontFamily> FontFamilyProperty =
            TextElement.FontFamilyProperty.AddOwner<TimeRuler>();

        public static readonly RoutedEvent<PlayheadChangedEventArgs> PlayheadChangedEvent =
            RoutedEvent.Register<TimeRuler, PlayheadChangedEventArgs>(nameof(PlayheadChanged), RoutingStrategies.Bubble);

        public static readonly RoutedEvent<RoutedEventArgs> ScrubStartedEvent =
            RoutedEvent.Register<TimeRuler, RoutedEventArgs>(nameof(ScrubStarted), RoutingStrategies.Bubble);

        public static readonly RoutedEvent<RoutedEventArgs> ScrubEndedEvent =
            RoutedEvent.Register<TimeRuler, RoutedEventArgs>(nameof(ScrubEnded), RoutingStrategies.Bubble);

        private readonly TimeViewportInput _input = new();
        private TimeViewport? _subscribed;
        private bool _scrubbing;

        static TimeRuler()
        {
            AffectsRender<TimeRuler>(ViewportProperty, PlayheadProperty, IsPlayheadVisibleProperty, MinLabelSpacingProperty,
                BackgroundProperty, TickBrushProperty, LabelBrushProperty, PlayheadBrushProperty, OutsideContentBrushProperty,
                RangeStartBrushProperty, RangeEndBrushProperty, ShowsPlayheadLabelProperty, MarkedTicksProperty, MarkBrushProperty,
                FontSizeProperty, FontFamilyProperty);
            ViewportProperty.Changed.AddClassHandler<TimeRuler>((r, e) => r.OnViewportChanged(e));
        }

        public TimeRuler()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
            MinHeight = 22;
            ClipToBounds = true;
        }

        /// <summary><c>Themes/TimeRuler.axaml</c> の ControlTheme。</summary>
        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(TimeRuler), nameof(TimeRuler));

        public TimeViewport? Viewport { get => GetValue(ViewportProperty); set => SetValue(ViewportProperty, value); }
        public long Playhead { get => GetValue(PlayheadProperty); set => SetValue(PlayheadProperty, value); }
        public bool IsPlayheadVisible { get => GetValue(IsPlayheadVisibleProperty); set => SetValue(IsPlayheadVisibleProperty, value); }
        public bool IsScrubEnabled { get => GetValue(IsScrubEnabledProperty); set => SetValue(IsScrubEnabledProperty, value); }
        public double MinLabelSpacing { get => GetValue(MinLabelSpacingProperty); set => SetValue(MinLabelSpacingProperty, value); }
        public IBrush? Background { get => GetValue(BackgroundProperty); set => SetValue(BackgroundProperty, value); }
        public IBrush? TickBrush { get => GetValue(TickBrushProperty); set => SetValue(TickBrushProperty, value); }
        public IBrush? LabelBrush { get => GetValue(LabelBrushProperty); set => SetValue(LabelBrushProperty, value); }
        public IBrush? PlayheadBrush { get => GetValue(PlayheadBrushProperty); set => SetValue(PlayheadBrushProperty, value); }
        public IBrush? OutsideContentBrush { get => GetValue(OutsideContentBrushProperty); set => SetValue(OutsideContentBrushProperty, value); }
        public IBrush? RangeStartBrush { get => GetValue(RangeStartBrushProperty); set => SetValue(RangeStartBrushProperty, value); }
        public IBrush? RangeEndBrush { get => GetValue(RangeEndBrushProperty); set => SetValue(RangeEndBrushProperty, value); }
        public bool ShowsPlayheadLabel { get => GetValue(ShowsPlayheadLabelProperty); set => SetValue(ShowsPlayheadLabelProperty, value); }
        public bool IsRangeEditable { get => GetValue(IsRangeEditableProperty); set => SetValue(IsRangeEditableProperty, value); }
        public IReadOnlyList<long>? MarkedTicks { get => GetValue(MarkedTicksProperty); set => SetValue(MarkedTicksProperty, value); }
        public IBrush? MarkBrush { get => GetValue(MarkBrushProperty); set => SetValue(MarkBrushProperty, value); }
        public bool IsDraggingRange => _rangeDrag != 0;

        public event EventHandler<RoutedEventArgs> ContentRangeChanged
        {
            add => AddHandler(ContentRangeChangedEvent, value);
            remove => RemoveHandler(ContentRangeChangedEvent, value);
        }
        public double FontSize { get => GetValue(FontSizeProperty); set => SetValue(FontSizeProperty, value); }
        public FontFamily FontFamily { get => GetValue(FontFamilyProperty); set => SetValue(FontFamilyProperty, value); }

        public bool IsScrubbing => _scrubbing;

        /// <summary>ユーザー操作で再生ヘッドが動いた(プログラムからの <see cref="Playhead"/> 代入では発火しない)。</summary>
        public event EventHandler<PlayheadChangedEventArgs> PlayheadChanged
        {
            add => AddHandler(PlayheadChangedEvent, value);
            remove => RemoveHandler(PlayheadChangedEvent, value);
        }

        public event EventHandler<RoutedEventArgs> ScrubStarted
        {
            add => AddHandler(ScrubStartedEvent, value);
            remove => RemoveHandler(ScrubStartedEvent, value);
        }

        public event EventHandler<RoutedEventArgs> ScrubEnded
        {
            add => AddHandler(ScrubEndedEvent, value);
            remove => RemoveHandler(ScrubEndedEvent, value);
        }

        // ---- ビューポート購読 ----

        private void OnViewportChanged(AvaloniaPropertyChangedEventArgs e)
        {
            if (_subscribed != null)
            {
                _subscribed.Changed -= OnViewportStateChanged;
            }
            _subscribed = e.NewValue as TimeViewport;
            if (_subscribed != null)
            {
                _subscribed.Changed += OnViewportStateChanged;
                if (Bounds.Width > 0)
                {
                    _subscribed.PixelWidth = Bounds.Width;
                }
            }
        }

        private void OnViewportStateChanged() => InvalidateVisual();

        protected override void OnSizeChanged(SizeChangedEventArgs e)
        {
            base.OnSizeChanged(e);
            if (Viewport != null && e.NewSize.Width > 0)
            {
                Viewport.PixelWidth = e.NewSize.Width;
            }
        }

        // ---- 描画 ----

        public override void Render(DrawingContext context)
        {
            Rect b = new(Bounds.Size);
            if (Background != null)
            {
                context.FillRectangle(Background, b);
            }
            TimeViewport? vp = Viewport;
            if (vp == null || b.Width <= 0 || b.Height <= 0)
            {
                return;
            }
            // 内容区間の外側を網掛け。
            IBrush? outside = OutsideContentBrush;
            if (outside != null)
            {
                if (vp.ContentStart.HasValue)
                {
                    double x = vp.TickToPixel(vp.ContentStart.Value);
                    if (x > 0) { context.FillRectangle(outside, new Rect(0, 0, Math.Min(x, b.Width), b.Height)); }
                }
                if (vp.ContentEnd.HasValue)
                {
                    double x = vp.TickToPixel(vp.ContentEnd.Value);
                    if (x < b.Width) { context.FillRectangle(outside, new Rect(Math.Max(0, x), 0, b.Width - Math.Max(0, x), b.Height)); }
                }
            }

            RulerTicks ticks = vp.ComputeRulerTicks(MinLabelSpacing);
            IBrush? tickBrush = TickBrush;
            IBrush? labelBrush = LabelBrush;
            var pen = tickBrush != null ? new Pen(tickBrush, 1) : null;
            double majorH = Math.Max(6, b.Height * 0.5);
            double minorH = Math.Max(3, b.Height * 0.25);
            double bottom = b.Height;

            if (pen != null)
            {
                foreach (RulerTick t in ticks.Minor)
                {
                    double x = Math.Round(t.X) + 0.5;
                    context.DrawLine(pen, new Point(x, bottom - minorH), new Point(x, bottom));
                }
                foreach (RulerTick t in ticks.Major)
                {
                    double x = Math.Round(t.X) + 0.5;
                    context.DrawLine(pen, new Point(x, bottom - majorH), new Point(x, bottom));
                }
            }
            if (labelBrush != null)
            {
                var typeface = new Typeface(FontFamily);
                double fontSize = FontSize > 0 ? FontSize : 11;
                foreach (RulerTick t in ticks.Major)
                {
                    if (t.Label == null) { continue; }
                    var ft = new FormattedText(t.Label, CultureInfo.InvariantCulture, FlowDirection.LeftToRight, typeface, fontSize, labelBrush);
                    double x = Math.Round(t.X) + 3;
                    if (x + ft.Width > b.Width + 1) { continue; }
                    context.DrawText(ft, new Point(x, Math.Max(0, bottom - majorH - ft.Height) * 0.5));
                }
            }

            // 目印(マーク): 上端の小さな旗と薄い縦線。
            if (MarkedTicks is { Count: > 0 } marks && MarkBrush != null)
            {
                var markPen = new Pen(MarkBrush, 1) { DashStyle = DashStyle.Dash };
                foreach (long m in marks)
                {
                    double mx = Math.Round(vp.TickToPixel(m)) + 0.5;
                    if (mx < -6 || mx > b.Width + 6) { continue; }
                    context.DrawLine(markPen, new Point(mx, 6), new Point(mx, bottom));
                    var flag = new StreamGeometry();
                    using (StreamGeometryContext g = flag.Open())
                    {
                        g.BeginFigure(new Point(mx, 0), true);
                        g.LineTo(new Point(mx + 7, 3.5));
                        g.LineTo(new Point(mx, 7));
                        g.EndFigure(true);
                    }
                    context.DrawGeometry(MarkBrush, null, flag);
                }
            }

            // 内容区間の括弧([ 緑 … ] 赤)。
            if (vp.ContentStart.HasValue && RangeStartBrush != null) { DrawBracket(context, vp.TickToPixel(vp.ContentStart.Value), bottom, RangeStartBrush, true); }
            if (vp.ContentEnd.HasValue && RangeEndBrush != null) { DrawBracket(context, vp.TickToPixel(vp.ContentEnd.Value), bottom, RangeEndBrush, false); }

            if (IsPlayheadVisible && PlayheadBrush != null)
            {
                double x = vp.TickToPixel(Playhead);
                if (x >= -8 && x <= b.Width + 8)
                {
                    double px = Math.Round(x) + 0.5;
                    context.DrawLine(new Pen(PlayheadBrush, 1.5), new Point(px, 0), new Point(px, bottom));
                    // 頭の三角(下向き)。
                    var head = new StreamGeometry();
                    using (StreamGeometryContext g = head.Open())
                    {
                        g.BeginFigure(new Point(px - 5, 0), true);
                        g.LineTo(new Point(px + 5, 0));
                        g.LineTo(new Point(px, 7));
                        g.EndFigure(true);
                    }
                    context.DrawGeometry(PlayheadBrush, null, head);
                    if (ShowsPlayheadLabel)
                    {
                        // 現在時刻のバッジ(頭の右)。
                        var ft = new FormattedText(vp.FormatTick(Playhead), CultureInfo.InvariantCulture, FlowDirection.LeftToRight,
                            new Typeface(FontFamily, FontStyle.Normal, FontWeight.SemiBold), FontSize > 0 ? FontSize : 11, Background ?? Brushes.Black);
                        var badge = new Rect(px + 6, 1, ft.Width + 8, ft.Height + 2);
                        if (badge.Right > b.Width) { badge = badge.WithX(px - 6 - badge.Width); }
                        context.FillRectangle(PlayheadBrush, badge, 3);
                        context.DrawText(ft, new Point(badge.X + 4, badge.Y + 1));
                    }
                }
            }
        }

        private static void DrawBracket(DrawingContext context, double x, double bottom, IBrush brush, bool start)
        {
            double px = Math.Round(x) + 0.5;
            var pen = new Pen(brush, 2);
            context.DrawLine(pen, new Point(px, 0), new Point(px, bottom));
            double dir = start ? 1 : -1;
            context.DrawLine(pen, new Point(px, 1), new Point(px + 5 * dir, 1));
            context.DrawLine(pen, new Point(px, bottom - 1), new Point(px + 5 * dir, bottom - 1));
        }

        // ---- 入力 ----

        protected override void OnPointerWheelChanged(PointerWheelEventArgs e)
        {
            base.OnPointerWheelChanged(e);
            TimeViewport? vp = Viewport;
            if (vp != null && _input.HandleWheel(vp, this, e))
            {
                e.Handled = true;
            }
        }

        protected override void OnPointerPressed(PointerPressedEventArgs e)
        {
            base.OnPointerPressed(e);
            TimeViewport? vp = Viewport;
            if (vp == null) { return; }
            if (_input.HandlePointerPressed(this, e))
            {
                e.Handled = true;
                return;
            }
            if (e.GetCurrentPoint(this).Properties.IsLeftButtonPressed && IsRangeEditable && HitRange(vp, e.GetPosition(this).X) is int which && which != 0)
            {
                // 括弧のドラッグ = 内容区間(ワークエリア)の編集。
                _rangeDrag = which;
                _rangeOther = which == 1 ? vp.ContentEnd!.Value : vp.ContentStart!.Value;
                e.Pointer.Capture(this);
                e.Handled = true;
                return;
            }
            if (IsScrubEnabled && e.GetCurrentPoint(this).Properties.IsLeftButtonPressed)
            {
                _scrubbing = true;
                PseudoClasses.Set(":scrubbing", true);
                e.Pointer.Capture(this);
                RaiseEvent(new RoutedEventArgs(ScrubStartedEvent));
                MovePlayheadTo(vp, e.GetPosition(this).X);
                e.Handled = true;
            }
        }

        protected override void OnPointerMoved(PointerEventArgs e)
        {
            base.OnPointerMoved(e);
            TimeViewport? vp = Viewport;
            if (vp == null) { return; }
            if (_input.HandlePointerMoved(vp, this, e))
            {
                e.Handled = true;
                return;
            }
            if (_rangeDrag != 0)
            {
                long tick = vp.SnapToLong(vp.PixelToTick(e.GetPosition(this).X));
                if (_rangeDrag == 1) { vp.SetContentRange(Math.Min(Math.Max(0, tick), _rangeOther - 1), _rangeOther); }
                else { vp.SetContentRange(_rangeOther, Math.Max(tick, _rangeOther + 1)); }
                e.Handled = true;
                return;
            }
            if (_scrubbing)
            {
                MovePlayheadTo(vp, e.GetPosition(this).X);
                e.Handled = true;
                return;
            }
            Cursor = IsRangeEditable && HitRange(vp, e.GetPosition(this).X) != 0 ? new Cursor(StandardCursorType.SizeWestEast) : Cursor.Default;
        }

        /// <summary>x が内容区間の括弧に当たるか: 1 = 開始 / 2 = 終了 / 0 = なし。</summary>
        private static int HitRange(TimeViewport vp, double x)
        {
            if (vp.ContentStart.HasValue && vp.ContentEnd.HasValue)
            {
                if (Math.Abs(vp.TickToPixel(vp.ContentStart.Value) - x) <= RangeHitWidth) { return 1; }
                if (Math.Abs(vp.TickToPixel(vp.ContentEnd.Value) - x) <= RangeHitWidth) { return 2; }
            }
            return 0;
        }

        protected override void OnPointerReleased(PointerReleasedEventArgs e)
        {
            base.OnPointerReleased(e);
            if (_input.HandlePointerReleased(this, e))
            {
                e.Handled = true;
                return;
            }
            if (_rangeDrag != 0)
            {
                _rangeDrag = 0;
                if (ReferenceEquals(e.Pointer.Captured, this)) { e.Pointer.Capture(null); }
                RaiseEvent(new RoutedEventArgs(ContentRangeChangedEvent));
                e.Handled = true;
                return;
            }
            if (_scrubbing)
            {
                EndScrub(e.Pointer);
                e.Handled = true;
            }
        }

        protected override void OnPointerCaptureLost(PointerCaptureLostEventArgs e)
        {
            base.OnPointerCaptureLost(e);
            _input.CancelPan(this);
            if (_scrubbing)
            {
                EndScrub(null);
            }
        }

        private void EndScrub(IPointer? pointer)
        {
            _scrubbing = false;
            PseudoClasses.Set(":scrubbing", false);
            if (pointer != null && ReferenceEquals(pointer.Captured, this))
            {
                pointer.Capture(null);
            }
            RaiseEvent(new RoutedEventArgs(ScrubEndedEvent));
        }

        private void MovePlayheadTo(TimeViewport vp, double x)
        {
            long tick = vp.PixelToTickSnapped(Math.Clamp(x, 0, Math.Max(0, Bounds.Width)));
            if (vp.ContentStart.HasValue && tick < vp.ContentStart.Value) { tick = vp.ContentStart.Value; }
            if (vp.ContentEnd.HasValue && tick > vp.ContentEnd.Value) { tick = vp.ContentEnd.Value; }
            long old = Playhead;
            if (tick == old) { return; }
            SetCurrentValue(PlayheadProperty, tick);
            RaiseEvent(new PlayheadChangedEventArgs(PlayheadChangedEvent, old, tick));
        }
    }
}
