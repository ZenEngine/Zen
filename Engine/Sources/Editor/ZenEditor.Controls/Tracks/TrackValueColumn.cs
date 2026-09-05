using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Data;
using Avalonia.Interactivity;
using Avalonia.Media;

namespace ZenEditor.Controls.Tracks
{
    /// <summary>
    /// 見出し列の右に並ぶ「値の列」。<see cref="TrackHeaderView"/>/<see cref="TrackAreaView"/> と同じ
    /// <see cref="TrackAreaState"/> の行配置とスクロールで、行ごとに <see cref="ChannelValueBox"/> を横に並べる
    /// (複数成分は等幅で分割)。中身と書き込み先は <see cref="Source"/>(<see cref="IChannelValueSource"/>)が決める。
    /// 表示値は <see cref="Playhead"/> 位置の評価値で、再生ヘッドが動くたびに更新する。
    /// </summary>
    public class TrackValueColumn : Control
    {
        public static readonly StyledProperty<TrackAreaState?> StateProperty =
            AvaloniaProperty.Register<TrackValueColumn, TrackAreaState?>(nameof(State));

        public static readonly StyledProperty<IChannelValueSource?> SourceProperty =
            AvaloniaProperty.Register<TrackValueColumn, IChannelValueSource?>(nameof(Source));

        public static readonly StyledProperty<long> PlayheadProperty =
            AvaloniaProperty.Register<TrackValueColumn, long>(nameof(Playhead), defaultBindingMode: BindingMode.TwoWay);

        public static readonly StyledProperty<IBrush?> BackgroundProperty =
            AvaloniaProperty.Register<TrackValueColumn, IBrush?>(nameof(Background));

        public static readonly StyledProperty<IBrush?> RowAltBrushProperty =
            AvaloniaProperty.Register<TrackValueColumn, IBrush?>(nameof(RowAltBrush));

        public static readonly StyledProperty<IBrush?> GroupRowBrushProperty =
            AvaloniaProperty.Register<TrackValueColumn, IBrush?>(nameof(GroupRowBrush));

        public static readonly StyledProperty<IBrush?> SelectedRowBrushProperty =
            AvaloniaProperty.Register<TrackValueColumn, IBrush?>(nameof(SelectedRowBrush));

        public static readonly StyledProperty<IBrush?> GridBrushProperty =
            AvaloniaProperty.Register<TrackValueColumn, IBrush?>(nameof(GridBrush));

        public static readonly StyledProperty<IReadOnlyList<IBrush>?> PaletteProperty =
            AvaloniaProperty.Register<TrackValueColumn, IReadOnlyList<IBrush>?>(nameof(Palette));

        private sealed class Slot
        {
            public required TrackRow Row;
            public required int Channel;
            public required ChannelValueBox Box;
            public bool Alive;
        }

        private readonly Dictionary<(TrackRow Row, int Channel), Slot> _slots = new();
        private TrackAreaState? _subscribedState;
        private IChannelValueSource? _subscribedSource;
        private bool _structureDirty = true;

        static TrackValueColumn()
        {
            AffectsRender<TrackValueColumn>(StateProperty, BackgroundProperty, RowAltBrushProperty, GroupRowBrushProperty, SelectedRowBrushProperty, GridBrushProperty);
            StateProperty.Changed.AddClassHandler<TrackValueColumn>((c, e) => c.OnStateChanged(e));
            SourceProperty.Changed.AddClassHandler<TrackValueColumn>((c, e) => c.OnSourceChanged(e));
            PlayheadProperty.Changed.AddClassHandler<TrackValueColumn>((c, _) => c.RefreshValues());
            PaletteProperty.Changed.AddClassHandler<TrackValueColumn>((c, _) => c.RefreshValues());
        }

        public TrackValueColumn()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
            ClipToBounds = true;
        }

        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(TrackValueColumn), nameof(TrackValueColumn));

        public TrackAreaState? State { get => GetValue(StateProperty); set => SetValue(StateProperty, value); }
        public IChannelValueSource? Source { get => GetValue(SourceProperty); set => SetValue(SourceProperty, value); }
        public long Playhead { get => GetValue(PlayheadProperty); set => SetValue(PlayheadProperty, value); }
        public IBrush? Background { get => GetValue(BackgroundProperty); set => SetValue(BackgroundProperty, value); }
        public IBrush? RowAltBrush { get => GetValue(RowAltBrushProperty); set => SetValue(RowAltBrushProperty, value); }
        public IBrush? GroupRowBrush { get => GetValue(GroupRowBrushProperty); set => SetValue(GroupRowBrushProperty, value); }
        public IBrush? SelectedRowBrush { get => GetValue(SelectedRowBrushProperty); set => SetValue(SelectedRowBrushProperty, value); }
        public IBrush? GridBrush { get => GetValue(GridBrushProperty); set => SetValue(GridBrushProperty, value); }
        public IReadOnlyList<IBrush>? Palette { get => GetValue(PaletteProperty); set => SetValue(PaletteProperty, value); }

        /// <summary>現在並んでいる値欄(テスト・診断用)。</summary>
        public IEnumerable<ChannelValueBox> Boxes
        {
            get
            {
                foreach (Slot s in _slots.Values) { yield return s.Box; }
            }
        }

        public ChannelValueBox? BoxOf(TrackRow row, int channel) => _slots.TryGetValue((row, channel), out Slot? s) ? s.Box : null;

        // ---- 購読 ----

        private void OnStateChanged(AvaloniaPropertyChangedEventArgs e)
        {
            if (_subscribedState != null)
            {
                _subscribedState.Invalidated -= OnStateInvalidated;
                _subscribedState.RowsChanged -= OnRowsChanged;
            }
            _subscribedState = e.NewValue as TrackAreaState;
            if (_subscribedState != null)
            {
                _subscribedState.Invalidated += OnStateInvalidated;
                _subscribedState.RowsChanged += OnRowsChanged;
            }
            _structureDirty = true;
            InvalidateMeasure();
        }

        private void OnSourceChanged(AvaloniaPropertyChangedEventArgs e)
        {
            if (_subscribedSource != null) { _subscribedSource.ValuesChanged -= RefreshValues; }
            _subscribedSource = e.NewValue as IChannelValueSource;
            if (_subscribedSource != null) { _subscribedSource.ValuesChanged += RefreshValues; }
            _structureDirty = true;
            InvalidateMeasure();
        }

        private void OnRowsChanged()
        {
            _structureDirty = true;
            InvalidateMeasure();
        }

        private void OnStateInvalidated()
        {
            // スクロール / 展開 / チャンネル変更。配置は Arrange で、値は Refresh で追従する。
            InvalidateArrange();
            InvalidateVisual();
            RefreshValues();
        }

        protected override void OnAttachedToVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnAttachedToVisualTree(e);
            if (Palette == null) { SetCurrentValue(PaletteProperty, TrackPalette.Resolve(this)); }
        }

        // ---- 値欄の生成と更新 ----

        /// <summary>行ツリーと Source から値欄の集合を作り直す(既存は使い回す)。</summary>
        private void EnsureStructure()
        {
            if (!_structureDirty) { return; }
            _structureDirty = false;
            foreach (Slot s in _slots.Values) { s.Alive = false; }
            TrackAreaState? state = State;
            IChannelValueSource? source = Source;
            if (state != null && source != null)
            {
                foreach (TrackRowLayout l in state.VisibleRows)
                {
                    IReadOnlyList<ChannelValueInfo> channels = source.ChannelsOf(l.Row, Playhead);
                    for (int i = 0; i < channels.Count; i++)
                    {
                        if (!_slots.TryGetValue((l.Row, i), out Slot? slot))
                        {
                            var box = new ChannelValueBox();
                            slot = new Slot { Row = l.Row, Channel = i, Box = box };
                            Hook(slot);
                            _slots[(l.Row, i)] = slot;
                            VisualChildren.Add(box);
                            LogicalChildren.Add(box);
                        }
                        slot.Alive = true;
                        Apply(slot.Box, channels[i], l.Row.Status);
                    }
                }
            }
            var dead = new List<(TrackRow, int)>();
            foreach (KeyValuePair<(TrackRow Row, int Channel), Slot> kv in _slots)
            {
                if (!kv.Value.Alive)
                {
                    VisualChildren.Remove(kv.Value.Box);
                    LogicalChildren.Remove(kv.Value.Box);
                    dead.Add(kv.Key);
                }
            }
            foreach ((TrackRow, int) key in dead) { _slots.Remove(key); }
        }

        private void Hook(Slot slot)
        {
            slot.Box.ValueEditStarted += (_, _) => Source?.BeginChannelEdit(slot.Row, slot.Channel);
            slot.Box.ValueChanged += (_, e) => Source?.SetChannelValue(slot.Row, slot.Channel, Playhead, e.NewValue);
            slot.Box.ValueEditEnded += (_, _) => Source?.EndChannelEdit(slot.Row, slot.Channel);
            slot.Box.KeyClicked += (_, _) => Source?.ToggleChannelKey(slot.Row, slot.Channel, Playhead);
        }

        private void Apply(ChannelValueBox box, in ChannelValueInfo info, TrackRowStatus slotRowStatus)
        {
            box.KeyState = info.State;
            box.Kind = info.Kind;
            box.ChoiceNames = info.ChoiceNames;
            box.ChoiceValues = info.ChoiceValues;
            box.FormatString = info.FormatString;
            box.Increment = info.Increment;
            box.AxisBrush = info.ColorIndex >= 0 ? TrackPalette.Pick(Palette, info.ColorIndex, Brushes.Gray) : null;
            if (!box.IsEditing) { box.Value = info.Value; }
            box.IsEnabled = slotRowStatus != TrackRowStatus.Error;
        }

        /// <summary>再生ヘッド位置での値とキー状態を流し込み直す。</summary>
        public void RefreshValues()
        {
            IChannelValueSource? source = Source;
            if (source == null) { return; }
            _structureDirty = true; // 行の増減も拾う(安価)
            EnsureStructure();
            InvalidateArrange();
            InvalidateVisual();
        }

        // ---- レイアウト ----

        protected override Size MeasureOverride(Size availableSize)
        {
            EnsureStructure();
            foreach (Slot s in _slots.Values) { s.Box.Measure(availableSize); }
            return new Size(double.IsInfinity(availableSize.Width) ? 160 : availableSize.Width, double.IsInfinity(availableSize.Height) ? 0 : availableSize.Height);
        }

        protected override Size ArrangeOverride(Size finalSize)
        {
            TrackAreaState? state = State;
            if (state == null) { return finalSize; }
            if (finalSize.Height > 0) { state.PixelHeight = finalSize.Height; }
            var perRow = new Dictionary<TrackRow, int>();
            foreach (Slot s in _slots.Values) { perRow[s.Row] = Math.Max(perRow.TryGetValue(s.Row, out int n) ? n : 0, s.Channel + 1); }
            foreach (Slot s in _slots.Values)
            {
                TrackRowLayout? lo = state.LayoutOf(s.Row);
                if (!lo.HasValue) { s.Box.Arrange(new Rect(0, -100, 0, 0)); continue; }
                TrackRowLayout l = lo.Value;
                int count = perRow[s.Row];
                double w = (finalSize.Width - 4) / count;
                double h = Math.Min(l.Height - 2, s.Box.DesiredSize.Height > 0 ? s.Box.DesiredSize.Height : 18);
                double y = l.Y - state.VerticalOffset + (l.Height - h) / 2;
                s.Box.Arrange(new Rect(2 + s.Channel * w, y, Math.Max(0, w - 2), h));
            }
            return finalSize;
        }

        public override void Render(DrawingContext context)
        {
            Rect b = new(Bounds.Size);
            if (Background != null) { context.FillRectangle(Background, b); }
            TrackAreaState? s = State;
            if (s == null) { return; }
            IBrush? alt = RowAltBrush, group = GroupRowBrush, selected = SelectedRowBrush;
            var sep = GridBrush != null ? new Pen(GridBrush, 1) : null;
            int i = 0;
            foreach (TrackRowLayout l in s.VisibleRows)
            {
                double y = l.Y - s.VerticalOffset;
                if (y + l.Height >= 0 && y <= b.Height)
                {
                    var r = new Rect(0, y, b.Width, l.Height);
                    if (l.Row.HasChildren && group != null) { context.FillRectangle(group, r); }
                    else if ((i & 1) == 1 && alt != null) { context.FillRectangle(alt, r); }
                    if (s.IsRowSelected(l.Row) && selected != null) { context.FillRectangle(selected, r); }
                    if (sep != null) { context.DrawLine(sep, new Point(0, y + l.Height - 0.5), new Point(b.Width, y + l.Height - 0.5)); }
                }
                i++;
            }
        }
    }
}
