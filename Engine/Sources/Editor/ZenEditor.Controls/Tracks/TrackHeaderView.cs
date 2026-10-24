using System;
using System.Collections.Generic;
using System.Globalization;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Documents;
using Avalonia.Data;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Media.Immutable;

namespace ZenEditor.Controls.Tracks
{
    /// <summary><see cref="TrackHeaderView.RowActivated"/> / <see cref="TrackHeaderView.RowContextRequested"/> / <see cref="TrackHeaderView.RowAddRequested"/> の引数。</summary>
    public sealed class TrackRowEventArgs : RoutedEventArgs
    {
        public TrackRowEventArgs(RoutedEvent routedEvent, TrackRow row) : base(routedEvent) { Row = row; }
        public TrackRow Row { get; }
    }

    /// <summary><see cref="TrackHeaderView.RowMoveRequested"/> の引数: 行を同じ親の中で <see cref="NewIndex"/> へ。</summary>
    public sealed class TrackRowMoveEventArgs : RoutedEventArgs
    {
        public TrackRowMoveEventArgs(RoutedEvent routedEvent, TrackRow row, int newIndex) : base(routedEvent)
        {
            Row = row;
            NewIndex = newIndex;
        }

        public TrackRow Row { get; }
        public int NewIndex { get; }
    }

    /// <summary>
    /// トラック領域の左側 = 行の見出し列(アウトライナ)。<see cref="TrackAreaView"/> と同じ <see cref="TrackAreaState"/> を見て
    /// 同じ行配置・スクロールで描くので縦に揃う。1 本のツリーとして描く:
    /// <list type="bullet">
    ///   <item>インデント線・展開マーク・種別の色帯・名前(親行は太字)。</item>
    ///   <item>名前の直後(<see cref="NameColumnWidth"/> 以降)に値欄(<see cref="ValueSource"/> があれば <see cref="TrackValueColumn"/> を内蔵)。</item>
    ///   <item>右端のアイコン(表示/ロック/追加)は行をホバーしたときと状態が ON のときだけ出す。</item>
    /// </list>
    /// 操作: クリック = 行選択(Ctrl = トグル、Shift = 加算)、展開マーク = 折りたたみ、目 = ミュート、鍵 = ロック、
    /// + = <see cref="RowAddRequested"/>(ホストがトラック追加メニューを出す)、ダブルクリック = <see cref="RowActivated"/>、
    /// 右クリック = <see cref="RowContextRequested"/>、ホイール = 縦スクロール。行の並べ替え(ドラッグ)はホストの領分。
    /// </summary>
    public class TrackHeaderView : Control
    {
        public static readonly StyledProperty<TrackAreaState?> StateProperty =
            AvaloniaProperty.Register<TrackHeaderView, TrackAreaState?>(nameof(State));

        public static readonly StyledProperty<IChannelValueSource?> ValueSourceProperty =
            AvaloniaProperty.Register<TrackHeaderView, IChannelValueSource?>(nameof(ValueSource));

        public static readonly StyledProperty<long> PlayheadProperty =
            AvaloniaProperty.Register<TrackHeaderView, long>(nameof(Playhead), defaultBindingMode: BindingMode.TwoWay);

        /// <summary>名前の列幅(px)。ここから右が値欄。</summary>
        public static readonly StyledProperty<double> NameColumnWidthProperty =
            AvaloniaProperty.Register<TrackHeaderView, double>(nameof(NameColumnWidth), 170);

        public static readonly StyledProperty<IBrush?> BackgroundProperty =
            AvaloniaProperty.Register<TrackHeaderView, IBrush?>(nameof(Background));

        public static readonly StyledProperty<IBrush?> RowAltBrushProperty =
            AvaloniaProperty.Register<TrackHeaderView, IBrush?>(nameof(RowAltBrush));

        public static readonly StyledProperty<IBrush?> GroupRowBrushProperty =
            AvaloniaProperty.Register<TrackHeaderView, IBrush?>(nameof(GroupRowBrush));

        public static readonly StyledProperty<IBrush?> SelectedRowBrushProperty =
            AvaloniaProperty.Register<TrackHeaderView, IBrush?>(nameof(SelectedRowBrush));

        public static readonly StyledProperty<IBrush?> HoverRowBrushProperty =
            AvaloniaProperty.Register<TrackHeaderView, IBrush?>(nameof(HoverRowBrush));

        public static readonly StyledProperty<IBrush?> GridBrushProperty =
            AvaloniaProperty.Register<TrackHeaderView, IBrush?>(nameof(GridBrush));

        public static readonly StyledProperty<IBrush?> ForegroundProperty =
            AvaloniaProperty.Register<TrackHeaderView, IBrush?>(nameof(Foreground));

        public static readonly StyledProperty<IBrush?> DimForegroundProperty =
            AvaloniaProperty.Register<TrackHeaderView, IBrush?>(nameof(DimForeground));

        public static readonly StyledProperty<IBrush?> ToggleActiveBrushProperty =
            AvaloniaProperty.Register<TrackHeaderView, IBrush?>(nameof(ToggleActiveBrush));

        /// <summary>Status = Error の行の名前色。</summary>
        public static readonly StyledProperty<IBrush?> ErrorBrushProperty =
            AvaloniaProperty.Register<TrackHeaderView, IBrush?>(nameof(ErrorBrush));

        /// <summary>Status = Warning の行の名前色。</summary>
        public static readonly StyledProperty<IBrush?> WarningBrushProperty =
            AvaloniaProperty.Register<TrackHeaderView, IBrush?>(nameof(WarningBrush));

        public static readonly StyledProperty<IReadOnlyList<IBrush>?> PaletteProperty =
            AvaloniaProperty.Register<TrackHeaderView, IReadOnlyList<IBrush>?>(nameof(Palette));

        public static readonly StyledProperty<double> IndentWidthProperty =
            AvaloniaProperty.Register<TrackHeaderView, double>(nameof(IndentWidth), 14);

        public static readonly StyledProperty<bool> ShowsTogglesProperty =
            AvaloniaProperty.Register<TrackHeaderView, bool>(nameof(ShowsToggles), true);

        public static readonly StyledProperty<double> FontSizeProperty =
            TextElement.FontSizeProperty.AddOwner<TrackHeaderView>();

        public static readonly StyledProperty<FontFamily> FontFamilyProperty =
            TextElement.FontFamilyProperty.AddOwner<TrackHeaderView>();

        public static readonly RoutedEvent<TrackRowEventArgs> RowActivatedEvent =
            RoutedEvent.Register<TrackHeaderView, TrackRowEventArgs>(nameof(RowActivated), RoutingStrategies.Bubble);

        public static readonly RoutedEvent<TrackRowEventArgs> RowContextRequestedEvent =
            RoutedEvent.Register<TrackHeaderView, TrackRowEventArgs>(nameof(RowContextRequested), RoutingStrategies.Bubble);

        public static readonly RoutedEvent<TrackRowEventArgs> RowAddRequestedEvent =
            RoutedEvent.Register<TrackHeaderView, TrackRowEventArgs>(nameof(RowAddRequested), RoutingStrategies.Bubble);

        public static readonly RoutedEvent<TrackRowMoveEventArgs> RowMoveRequestedEvent =
            RoutedEvent.Register<TrackHeaderView, TrackRowMoveEventArgs>(nameof(RowMoveRequested), RoutingStrategies.Bubble);

        /// <summary>行をドラッグで並べ替えられるか(同じ親の中だけ。適用はホストが <see cref="RowMoveRequested"/> で行う)。</summary>
        public static readonly StyledProperty<bool> IsReorderEnabledProperty =
            AvaloniaProperty.Register<TrackHeaderView, bool>(nameof(IsReorderEnabled), true);

        private TrackRow? _dragRow;
        private double _dragStartY;
        private bool _dragging;
        private int _dropIndex = -1;
        private double _dropLineY = -1;

        private const double ExpanderWidth = 14;
        private const double BandWidth = 3;
        private const double IconSize = 16;
        private const double IconGap = 2;

        private TrackAreaState? _subscribed;
        private TrackValueColumn? _values;
        private TrackRow? _hoverRow;

        static TrackHeaderView()
        {
            AffectsRender<TrackHeaderView>(StateProperty, NameColumnWidthProperty, BackgroundProperty, RowAltBrushProperty, GroupRowBrushProperty,
                SelectedRowBrushProperty, HoverRowBrushProperty, GridBrushProperty, ForegroundProperty, DimForegroundProperty, ToggleActiveBrushProperty,
                ErrorBrushProperty, WarningBrushProperty,
                PaletteProperty, IndentWidthProperty, ShowsTogglesProperty, FontSizeProperty, FontFamilyProperty);
            AffectsArrange<TrackHeaderView>(NameColumnWidthProperty, ShowsTogglesProperty);
            StateProperty.Changed.AddClassHandler<TrackHeaderView>((v, e) => v.OnStateChanged(e));
            ValueSourceProperty.Changed.AddClassHandler<TrackHeaderView>((v, _) => v.EnsureValueColumn());
            PlayheadProperty.Changed.AddClassHandler<TrackHeaderView>((v, _) => { if (v._values != null) { v._values.Playhead = v.Playhead; } });
            FocusableProperty.OverrideDefaultValue<TrackHeaderView>(true);
        }

        public TrackHeaderView()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
            ClipToBounds = true;
        }

        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(TrackHeaderView), nameof(TrackHeaderView));

        public TrackAreaState? State { get => GetValue(StateProperty); set => SetValue(StateProperty, value); }
        /// <summary>値欄の中身と書き込み先。null = 値欄なし(見出しだけ)。</summary>
        public IChannelValueSource? ValueSource { get => GetValue(ValueSourceProperty); set => SetValue(ValueSourceProperty, value); }
        public long Playhead { get => GetValue(PlayheadProperty); set => SetValue(PlayheadProperty, value); }
        public double NameColumnWidth { get => GetValue(NameColumnWidthProperty); set => SetValue(NameColumnWidthProperty, value); }
        public IBrush? Background { get => GetValue(BackgroundProperty); set => SetValue(BackgroundProperty, value); }
        public IBrush? RowAltBrush { get => GetValue(RowAltBrushProperty); set => SetValue(RowAltBrushProperty, value); }
        public IBrush? GroupRowBrush { get => GetValue(GroupRowBrushProperty); set => SetValue(GroupRowBrushProperty, value); }
        public IBrush? SelectedRowBrush { get => GetValue(SelectedRowBrushProperty); set => SetValue(SelectedRowBrushProperty, value); }
        public IBrush? HoverRowBrush { get => GetValue(HoverRowBrushProperty); set => SetValue(HoverRowBrushProperty, value); }
        public IBrush? GridBrush { get => GetValue(GridBrushProperty); set => SetValue(GridBrushProperty, value); }
        public IBrush? Foreground { get => GetValue(ForegroundProperty); set => SetValue(ForegroundProperty, value); }
        public IBrush? DimForeground { get => GetValue(DimForegroundProperty); set => SetValue(DimForegroundProperty, value); }
        public IBrush? ToggleActiveBrush { get => GetValue(ToggleActiveBrushProperty); set => SetValue(ToggleActiveBrushProperty, value); }
        public IBrush? ErrorBrush { get => GetValue(ErrorBrushProperty); set => SetValue(ErrorBrushProperty, value); }
        public IBrush? WarningBrush { get => GetValue(WarningBrushProperty); set => SetValue(WarningBrushProperty, value); }
        public IReadOnlyList<IBrush>? Palette { get => GetValue(PaletteProperty); set => SetValue(PaletteProperty, value); }
        public double IndentWidth { get => GetValue(IndentWidthProperty); set => SetValue(IndentWidthProperty, value); }
        /// <summary>右端の表示 / ロック / 追加アイコンを出すか。</summary>
        public bool ShowsToggles { get => GetValue(ShowsTogglesProperty); set => SetValue(ShowsTogglesProperty, value); }
        public double FontSize { get => GetValue(FontSizeProperty); set => SetValue(FontSizeProperty, value); }
        public FontFamily FontFamily { get => GetValue(FontFamilyProperty); set => SetValue(FontFamilyProperty, value); }

        /// <summary>内蔵の値の列(ValueSource があるとき)。</summary>
        public TrackValueColumn? ValueColumn => _values;
        public TrackRow? HoverRow => _hoverRow;

        public event EventHandler<TrackRowEventArgs> RowActivated
        {
            add => AddHandler(RowActivatedEvent, value);
            remove => RemoveHandler(RowActivatedEvent, value);
        }

        public event EventHandler<TrackRowEventArgs> RowContextRequested
        {
            add => AddHandler(RowContextRequestedEvent, value);
            remove => RemoveHandler(RowContextRequestedEvent, value);
        }

        /// <summary>行の「+」が押された(トラック / バインディングの追加メニューをホストが出す)。</summary>
        public event EventHandler<TrackRowEventArgs> RowAddRequested
        {
            add => AddHandler(RowAddRequestedEvent, value);
            remove => RemoveHandler(RowAddRequestedEvent, value);
        }

        /// <summary>行がドラッグで同じ親の別位置へ落とされた(並べ替えの適用はホスト)。</summary>
        public event EventHandler<TrackRowMoveEventArgs> RowMoveRequested
        {
            add => AddHandler(RowMoveRequestedEvent, value);
            remove => RemoveHandler(RowMoveRequestedEvent, value);
        }

        public bool IsReorderEnabled { get => GetValue(IsReorderEnabledProperty); set => SetValue(IsReorderEnabledProperty, value); }
        public bool IsDraggingRow => _dragging;

        /// <summary>ホイール 1 ノッチの縦スクロール量(px)。</summary>
        public double WheelScrollPixels { get; set; } = 48;

        private void OnStateChanged(AvaloniaPropertyChangedEventArgs e)
        {
            if (_subscribed != null) { _subscribed.Invalidated -= OnStateInvalidated; }
            _subscribed = e.NewValue as TrackAreaState;
            if (_subscribed != null) { _subscribed.Invalidated += OnStateInvalidated; }
            if (_values != null) { _values.State = _subscribed; }
        }

        private void OnStateInvalidated() => InvalidateVisual();

        private void EnsureValueColumn()
        {
            IChannelValueSource? source = ValueSource;
            if (source == null)
            {
                if (_values != null)
                {
                    VisualChildren.Remove(_values);
                    LogicalChildren.Remove(_values);
                    _values = null;
                }
                return;
            }
            if (_values == null)
            {
                // 行の背景は自分が描くので、列側の下地は消す(値欄だけを重ねる)。
                _values = new TrackValueColumn { Background = null, RowAltBrush = null, GroupRowBrush = null, SelectedRowBrush = null, GridBrush = null };
                VisualChildren.Add(_values);
                LogicalChildren.Add(_values);
            }
            _values.State = State;
            _values.Source = source;
            _values.Playhead = Playhead;
            InvalidateArrange();
        }

        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            if (Palette == null) { SetCurrentValue(PaletteProperty, TrackPalette.Resolve(this)); }
        }

        private double ToggleAreaWidth => ShowsToggles ? IconSize * 3 + IconGap * 3 + 4 : 4;

        protected override Size MeasureOverride(Size availableSize)
        {
            _values?.Measure(availableSize);
            return new Size(double.IsInfinity(availableSize.Width) ? NameColumnWidth + 160 : availableSize.Width, double.IsInfinity(availableSize.Height) ? 0 : availableSize.Height);
        }

        protected override Size ArrangeOverride(Size finalSize)
        {
            if (_values != null)
            {
                double x = NameColumnWidth;
                double w = Math.Max(0, finalSize.Width - x - ToggleAreaWidth);
                _values.Arrange(new Rect(x, 0, w, finalSize.Height));
            }
            return finalSize;
        }

        // ---- 部位のヒット判定(ビュー座標) ----

        public enum Part : byte { None, Expander, Body, Mute, Lock, Add }

        /// <summary>y にある行と、x が当たる部位。</summary>
        public (TrackRow? Row, Part Part) HitTest(double x, double y)
        {
            TrackAreaState? s = State;
            if (s == null) { return (null, Part.None); }
            TrackRowLayout? lo = s.RowAt(y);
            if (!lo.HasValue) { return (null, Part.None); }
            TrackRowLayout l = lo.Value;
            double ex = ExpanderX(l);
            if (l.Row.HasChildren && x >= ex && x < ex + ExpanderWidth) { return (l.Row, Part.Expander); }
            if (ShowsToggles)
            {
                double w = Bounds.Width;
                if (x >= IconX(w, 0) && x < IconX(w, 0) + IconSize) { return (l.Row, Part.Lock); }
                if (x >= IconX(w, 1) && x < IconX(w, 1) + IconSize) { return (l.Row, Part.Mute); }
                if (ShowsAdd(l.Row) && x >= IconX(w, 2) && x < IconX(w, 2) + IconSize) { return (l.Row, Part.Add); }
            }
            return (l.Row, Part.Body);
        }

        // 右端から 0 = 鍵, 1 = 目, 2 = +。
        private static double IconX(double width, int slot) => width - 4 - IconSize * (slot + 1) - IconGap * slot;

        private double ExpanderX(in TrackRowLayout l) => 4 + l.Depth * IndentWidth;

        /// <summary>「+」を出す行 = チャンネルを持たない行(バインディング / まとめ行)。</summary>
        private static bool ShowsAdd(TrackRow row) => row.Keys == null && row.Sections == null;

        // ---- 描画 ----

        public override void Render(DrawingContext context)
        {
            Rect b = new(Bounds.Size);
            if (Background != null) { context.FillRectangle(Background, b); }
            TrackAreaState? s = State;
            if (s == null || b.Width <= 0 || b.Height <= 0) { return; }

            IBrush? alt = RowAltBrush, group = GroupRowBrush, selected = SelectedRowBrush, hover = HoverRowBrush;
            var sep = GridBrush != null ? new Pen(GridBrush, 1) : null;
            IBrush fg = Foreground ?? Brushes.White;
            IBrush dim = DimForeground ?? fg;
            IBrush active = ToggleActiveBrush ?? fg;
            var typeface = new Typeface(FontFamily);
            var bold = new Typeface(FontFamily, FontStyle.Normal, FontWeight.SemiBold);
            double fontSize = FontSize > 0 ? FontSize : 11;
            int i = 0;
            foreach (TrackRowLayout l in s.VisibleRows)
            {
                double y = l.Y - s.VerticalOffset;
                if (y + l.Height < 0 || y > b.Height) { i++; continue; }
                TrackRow row = l.Row;
                bool isGroup = row.Keys == null && row.Sections == null;
                bool hovered = ReferenceEquals(row, _hoverRow);
                var r = new Rect(0, y, b.Width, l.Height);
                if (isGroup && group != null) { context.FillRectangle(group, r); }
                else if ((i & 1) == 1 && alt != null) { context.FillRectangle(alt, r); }
                if (s.IsRowSelected(row) && selected != null) { context.FillRectangle(selected, r); }
                else if (hovered && hover != null) { context.FillRectangle(hover, r); }
                if (sep != null) { context.DrawLine(sep, new Point(0, y + l.Height - 0.5), new Point(b.Width, y + l.Height - 0.5)); }

                // インデント線(親の展開マークの真下)。
                if (sep != null)
                {
                    for (int d = 1; d <= l.Depth; d++)
                    {
                        double gx = Math.Round(4 + (d - 1) * IndentWidth + ExpanderWidth / 2) + 0.5;
                        context.DrawLine(sep, new Point(gx, y), new Point(gx, y + l.Height));
                    }
                }

                double cy = y + l.Height / 2;
                double ex = ExpanderX(l);
                if (row.HasChildren) { DrawExpander(context, ex + ExpanderWidth / 2, cy, row.IsExpanded, dim); }
                double x = ex + ExpanderWidth;
                if (!isGroup)
                {
                    IBrush band = TrackPalette.Pick(Palette, row.ColorIndex, fg);
                    context.FillRectangle(band, new Rect(x, y + 3, BandWidth, Math.Max(1, l.Height - 6)), 1);
                    x += BandWidth + 6;
                }
                else
                {
                    x += 2;
                }
                // 健全性: Error は赤 + 警告印、Warning は黄。名前の色で示し、理由はツールチップ(ホバー時に設定)。
                IBrush nameBrush = row.IsMuted ? dim : fg;
                if (row.Status == TrackRowStatus.Error && ErrorBrush != null) { nameBrush = ErrorBrush; }
                else if (row.Status == TrackRowStatus.Warning && WarningBrush != null) { nameBrush = WarningBrush; }
                if (row.Status != TrackRowStatus.Normal)
                {
                    DrawStatusMark(context, x + 6, cy, nameBrush);
                    x += 14;
                }
                double right = Math.Min(NameColumnWidth, b.Width - ToggleAreaWidth) - 4;
                if (right > x)
                {
                    var ft = new FormattedText(row.Name, CultureInfo.InvariantCulture, FlowDirection.LeftToRight, isGroup ? bold : typeface,
                        isGroup ? fontSize + 1 : fontSize, nameBrush);
                    ft.MaxTextWidth = right - x;
                    ft.MaxLineCount = 1;
                    ft.Trimming = TextTrimming.CharacterEllipsis;
                    context.DrawText(ft, new Point(x, cy - ft.Height / 2));
                }
                if (_dragging && _dropLineY >= 0 && sep != null)
                {
                    var dropPen = new Pen(ToggleActiveBrush ?? fg, 2);
                    context.DrawLine(dropPen, new Point(0, _dropLineY), new Point(b.Width, _dropLineY));
                }
                if (ShowsToggles)
                {
                    bool showIcons = hovered;
                    if (showIcons || row.IsLocked) { DrawLock(context, IconX(b.Width, 0), cy, row.IsLocked ? active : dim, row.IsLocked); }
                    if (showIcons || row.IsMuted) { DrawEye(context, IconX(b.Width, 1), cy, row.IsMuted ? active : dim, row.IsMuted); }
                    if (showIcons && ShowsAdd(row)) { DrawPlus(context, IconX(b.Width, 2), cy, dim); }
                }
                i++;
            }
        }

        // 警告印: 三角の中に「!」。
        private static void DrawStatusMark(DrawingContext context, double cx, double cy, IBrush brush)
        {
            var g = new StreamGeometry();
            using (StreamGeometryContext c = g.Open())
            {
                c.BeginFigure(new Point(cx, cy - 5.5), true);
                c.LineTo(new Point(cx + 6, cy + 5));
                c.LineTo(new Point(cx - 6, cy + 5));
                c.EndFigure(true);
            }
            context.DrawGeometry(brush, null, g);
            var dark = new ImmutableSolidColorBrush(Color.FromArgb(220, 20, 20, 20));
            context.FillRectangle(dark, new Rect(cx - 0.75, cy - 2, 1.5, 4));
            context.FillRectangle(dark, new Rect(cx - 0.75, cy + 2.8, 1.5, 1.5));
        }

        private static void DrawExpander(DrawingContext context, double cx, double cy, bool expanded, IBrush brush)
        {
            const double r = 3.5;
            var g = new StreamGeometry();
            using (StreamGeometryContext c = g.Open())
            {
                if (expanded)
                {
                    c.BeginFigure(new Point(cx - r, cy - r / 2), true);
                    c.LineTo(new Point(cx + r, cy - r / 2));
                    c.LineTo(new Point(cx, cy + r / 2 + 1));
                }
                else
                {
                    c.BeginFigure(new Point(cx - r / 2, cy - r), true);
                    c.LineTo(new Point(cx + r / 2 + 1, cy));
                    c.LineTo(new Point(cx - r / 2, cy + r));
                }
                c.EndFigure(true);
            }
            context.DrawGeometry(brush, null, g);
        }

        // 目(ミュート = 斜線入り)。
        private static void DrawEye(DrawingContext context, double x, double cy, IBrush brush, bool muted)
        {
            var pen = new Pen(brush, 1.2, lineCap: PenLineCap.Round);
            double cx = x + IconSize / 2;
            var g = new StreamGeometry();
            using (StreamGeometryContext c = g.Open())
            {
                c.BeginFigure(new Point(cx - 6, cy), false);
                c.QuadraticBezierTo(new Point(cx, cy - 6.5), new Point(cx + 6, cy));
                c.QuadraticBezierTo(new Point(cx, cy + 6.5), new Point(cx - 6, cy));
                c.EndFigure(true);
            }
            context.DrawGeometry(null, pen, g);
            context.DrawEllipse(brush, null, new Point(cx, cy), 1.8, 1.8);
            if (muted) { context.DrawLine(pen, new Point(cx - 6, cy + 5.5), new Point(cx + 6, cy - 5.5)); }
        }

        // 鍵(ロック = 掛け金を閉じる)。
        private static void DrawLock(DrawingContext context, double x, double cy, IBrush brush, bool locked)
        {
            var pen = new Pen(brush, 1.2, lineCap: PenLineCap.Round);
            double cx = x + IconSize / 2;
            var body = new Rect(cx - 4.5, cy - 0.5, 9, 6.5);
            if (locked) { context.FillRectangle(brush, body, 1); } else { context.DrawRectangle(null, pen, body, 1, 1); }
            var g = new StreamGeometry();
            using (StreamGeometryContext c = g.Open())
            {
                double top = cy - 5.5;
                c.BeginFigure(new Point(cx - 3, cy - 0.5), false);
                c.LineTo(new Point(cx - 3, top + 2.5));
                c.ArcTo(new Point(cx + 3, top + 2.5), new Size(3, 3), 0, false, SweepDirection.Clockwise);
                c.LineTo(new Point(cx + 3, locked ? cy - 0.5 : cy - 2.5));
                c.EndFigure(false);
            }
            context.DrawGeometry(null, pen, g);
        }

        private static void DrawPlus(DrawingContext context, double x, double cy, IBrush brush)
        {
            var pen = new Pen(brush, 1.4, lineCap: PenLineCap.Round);
            double cx = x + IconSize / 2;
            context.DrawLine(pen, new Point(cx - 4.5, cy), new Point(cx + 4.5, cy));
            context.DrawLine(pen, new Point(cx, cy - 4.5), new Point(cx, cy + 4.5));
        }

        // ---- 入力 ----

        protected override void OnPointerWheelChanged(PointerWheelEventArgs e)
        {
            base.OnPointerWheelChanged(e);
            TrackAreaState? s = State;
            if (s == null) { return; }
            double delta = e.Delta.Y != 0 ? e.Delta.Y : e.Delta.X;
            if (delta == 0) { return; }
            s.ScrollBy(-delta * WheelScrollPixels);
            e.Handled = true;
        }

        protected override void OnPointerMoved(PointerEventArgs e)
        {
            base.OnPointerMoved(e);
            Point p = e.GetPosition(this);
            if (_dragRow != null)
            {
                if (!_dragging && Math.Abs(p.Y - _dragStartY) >= 4) { _dragging = true; }
                if (_dragging)
                {
                    UpdateDrop(p.Y);
                    InvalidateVisual();
                }
                return;
            }
            (TrackRow? row, _) = HitTest(p.X, p.Y);
            if (!ReferenceEquals(row, _hoverRow))
            {
                _hoverRow = row;
                ToolTip.SetTip(this, row?.Status != TrackRowStatus.Normal ? row?.StatusText : null);
                InvalidateVisual();
            }
        }

        protected override void OnPointerExited(PointerEventArgs e)
        {
            base.OnPointerExited(e);
            if (_hoverRow != null)
            {
                _hoverRow = null;
                InvalidateVisual();
            }
        }

        protected override void OnPointerReleased(PointerReleasedEventArgs e)
        {
            base.OnPointerReleased(e);
            if (_dragRow == null) { return; }
            TrackRow row = _dragRow;
            bool dragging = _dragging;
            int target = _dropIndex;
            _dragRow = null;
            _dragging = false;
            _dropIndex = -1;
            _dropLineY = -1;
            if (ReferenceEquals(e.Pointer.Captured, this)) { e.Pointer.Capture(null); }
            InvalidateVisual();
            if (dragging && target >= 0)
            {
                TrackRowCollection siblings = row.Parent?.Children ?? State!.Rows;
                int current = siblings.IndexOf(row);
                // 挿入位置は「行を抜いた後」の添字に直す。
                int newIndex = target > current ? target - 1 : target;
                if (newIndex != current) { RaiseEvent(new TrackRowMoveEventArgs(RowMoveRequestedEvent, row, newIndex)); }
            }
            e.Handled = true;
        }

        protected override void OnPointerCaptureLost(PointerCaptureLostEventArgs e)
        {
            base.OnPointerCaptureLost(e);
            _dragRow = null;
            _dragging = false;
            _dropIndex = -1;
            _dropLineY = -1;
            InvalidateVisual();
        }

        // ドロップ先 = 同じ親の兄弟の間。ポインタ y に最も近い境界。
        private void UpdateDrop(double y)
        {
            TrackAreaState? s = State;
            if (s == null || _dragRow == null) { return; }
            TrackRowCollection siblings = _dragRow.Parent?.Children ?? s.Rows;
            double best = double.MaxValue;
            _dropIndex = -1;
            for (int i = 0; i <= siblings.Count; i++)
            {
                double boundary;
                if (i < siblings.Count)
                {
                    TrackRowLayout? l = s.LayoutOf(siblings[i]);
                    if (!l.HasValue) { continue; }
                    boundary = l.Value.Y - s.VerticalOffset;
                }
                else
                {
                    // 最後の兄弟(とその子孫)の下端。
                    TrackRow last = siblings[siblings.Count - 1];
                    TrackRowLayout? l = s.LayoutOf(last);
                    if (!l.HasValue) { continue; }
                    boundary = SubtreeBottom(s, last) - s.VerticalOffset;
                }
                double d = Math.Abs(boundary - y);
                if (d < best) { best = d; _dropIndex = i; _dropLineY = Math.Round(boundary) + 0.5; }
            }
        }

        private static double SubtreeBottom(TrackAreaState s, TrackRow row)
        {
            double bottom = s.LayoutOf(row)!.Value.Bottom;
            foreach (TrackRow d in row.Descendants())
            {
                TrackRowLayout? l = s.LayoutOf(d);
                if (l.HasValue) { bottom = Math.Max(bottom, l.Value.Bottom); }
            }
            return bottom;
        }

        protected override void OnPointerPressed(PointerPressedEventArgs e)
        {
            base.OnPointerPressed(e);
            TrackAreaState? s = State;
            if (s == null) { return; }
            Point p = e.GetPosition(this);
            (TrackRow? row, Part part) = HitTest(p.X, p.Y);
            PointerPointProperties props = e.GetCurrentPoint(this).Properties;
            if (props.IsRightButtonPressed)
            {
                if (row != null)
                {
                    if (!s.IsRowSelected(row)) { s.SelectRow(row); }
                    RaiseEvent(new TrackRowEventArgs(RowContextRequestedEvent, row));
                    e.Handled = true;
                }
                return;
            }
            if (!props.IsLeftButtonPressed) { return; }
            Focus();
            if (row == null)
            {
                if (e.KeyModifiers == KeyModifiers.None) { s.ClearRowSelection(); }
                return;
            }
            switch (part)
            {
                case Part.Expander:
                    s.ToggleExpanded(row);
                    break;
                case Part.Mute:
                    row.IsMuted = !row.IsMuted;
                    break;
                case Part.Lock:
                    row.IsLocked = !row.IsLocked;
                    break;
                case Part.Add:
                    if (!s.IsRowSelected(row)) { s.SelectRow(row); }
                    RaiseEvent(new TrackRowEventArgs(RowAddRequestedEvent, row));
                    break;
                default:
                    if (e.ClickCount == 2)
                    {
                        RaiseEvent(new TrackRowEventArgs(RowActivatedEvent, row));
                    }
                    else if ((e.KeyModifiers & KeyModifiers.Control) != 0) { s.ToggleRowSelect(row); }
                    else if ((e.KeyModifiers & KeyModifiers.Shift) != 0) { s.SelectRow(row, additive: true); }
                    else
                    {
                        s.SelectRow(row);
                        if (IsReorderEnabled && (row.Parent?.Children ?? s.Rows).Count > 1)
                        {
                            _dragRow = row;
                            _dragStartY = p.Y;
                            e.Pointer.Capture(this);
                        }
                    }
                    break;
            }
            e.Handled = true;
        }
    }
}
