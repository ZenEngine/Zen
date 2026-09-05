using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Metadata;
using Avalonia.Controls.Primitives;
using Avalonia.Data;
using Avalonia.Interactivity;

namespace ZenEditor.Controls.Timeline
{
    /// <summary>
    /// 再生操作の帯(lookless)。先頭へ / 1 フレーム戻る / 再生・一時停止 / 1 フレーム進む / 末尾へ / ループ + 現在フレームの数値欄。
    /// 時計は持たない — <see cref="IsPlaying"/> を立てるだけで、tick を進めるのはホスト(実機再生・IPC)。
    /// <see cref="Playhead"/> はユーザー操作(ボタン・数値欄)で変わると <see cref="PlayheadChanged"/> を出す(コードからの代入では出ない)。
    /// 範囲 <see cref="RangeStart"/>..<see cref="RangeEnd"/> は先頭/末尾ボタンと数値欄のクランプに使う。
    /// テンプレート部品: PART_ToStart / PART_StepBack / PART_PlayPause / PART_StepForward / PART_ToEnd(Button)、
    /// PART_Loop(ToggleButton)、PART_Frame(NumericBox)。いずれも任意。擬似クラス: <c>:playing</c>。
    /// </summary>
    [TemplatePart(PartToStart, typeof(Button), IsRequired = false)]
    [TemplatePart(PartStepBack, typeof(Button), IsRequired = false)]
    [TemplatePart(PartPlayPause, typeof(Button), IsRequired = false)]
    [TemplatePart(PartStepForward, typeof(Button), IsRequired = false)]
    [TemplatePart(PartToEnd, typeof(Button), IsRequired = false)]
    [TemplatePart(PartLoop, typeof(ToggleButton), IsRequired = false)]
    [TemplatePart(PartFrame, typeof(NumericBox), IsRequired = false)]
    [PseudoClasses(":playing")]
    public class TransportBar : TemplatedControl
    {
        public const string PartToStart = "PART_ToStart";
        public const string PartStepBack = "PART_StepBack";
        public const string PartPlayPause = "PART_PlayPause";
        public const string PartStepForward = "PART_StepForward";
        public const string PartToEnd = "PART_ToEnd";
        public const string PartLoop = "PART_Loop";
        public const string PartFrame = "PART_Frame";

        public static readonly StyledProperty<long> PlayheadProperty =
            AvaloniaProperty.Register<TransportBar, long>(nameof(Playhead), defaultBindingMode: BindingMode.TwoWay);

        public static readonly StyledProperty<bool> IsPlayingProperty =
            AvaloniaProperty.Register<TransportBar, bool>(nameof(IsPlaying), defaultBindingMode: BindingMode.TwoWay);

        public static readonly StyledProperty<bool> IsLoopingProperty =
            AvaloniaProperty.Register<TransportBar, bool>(nameof(IsLooping), defaultBindingMode: BindingMode.TwoWay);

        public static readonly StyledProperty<long> RangeStartProperty =
            AvaloniaProperty.Register<TransportBar, long>(nameof(RangeStart));

        public static readonly StyledProperty<long> RangeEndProperty =
            AvaloniaProperty.Register<TransportBar, long>(nameof(RangeEnd), 100);

        public static readonly RoutedEvent<PlayheadChangedEventArgs> PlayheadChangedEvent =
            RoutedEvent.Register<TransportBar, PlayheadChangedEventArgs>(nameof(PlayheadChanged), RoutingStrategies.Bubble);

        private Button? _toStart, _stepBack, _playPause, _stepForward, _toEnd;
        private ToggleButton? _loop;
        private NumericBox? _frame;
        private bool _syncing;

        static TransportBar()
        {
            PlayheadProperty.Changed.AddClassHandler<TransportBar>((c, _) => c.SyncFrame());
            IsPlayingProperty.Changed.AddClassHandler<TransportBar>((c, e) => c.PseudoClasses.Set(":playing", e.NewValue is true));
            IsLoopingProperty.Changed.AddClassHandler<TransportBar>((c, _) => c.SyncLoop());
            RangeStartProperty.Changed.AddClassHandler<TransportBar>((c, _) => c.SyncRange());
            RangeEndProperty.Changed.AddClassHandler<TransportBar>((c, _) => c.SyncRange());
        }

        public TransportBar()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
        }

        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(TransportBar), nameof(TransportBar));

        public long Playhead { get => GetValue(PlayheadProperty); set => SetValue(PlayheadProperty, value); }
        public bool IsPlaying { get => GetValue(IsPlayingProperty); set => SetValue(IsPlayingProperty, value); }
        public bool IsLooping { get => GetValue(IsLoopingProperty); set => SetValue(IsLoopingProperty, value); }
        public long RangeStart { get => GetValue(RangeStartProperty); set => SetValue(RangeStartProperty, value); }
        public long RangeEnd { get => GetValue(RangeEndProperty); set => SetValue(RangeEndProperty, value); }

        /// <summary>ユーザー操作で再生ヘッドが動いた。</summary>
        public event EventHandler<PlayheadChangedEventArgs> PlayheadChanged
        {
            add => AddHandler(PlayheadChangedEvent, value);
            remove => RemoveHandler(PlayheadChangedEvent, value);
        }

        public Button? PlayPauseButton => _playPause;
        public NumericBox? FrameBox => _frame;

        protected override void OnApplyTemplate(TemplateAppliedEventArgs e)
        {
            base.OnApplyTemplate(e);
            Unhook();
            _toStart = e.NameScope.Find<Button>(PartToStart);
            _stepBack = e.NameScope.Find<Button>(PartStepBack);
            _playPause = e.NameScope.Find<Button>(PartPlayPause);
            _stepForward = e.NameScope.Find<Button>(PartStepForward);
            _toEnd = e.NameScope.Find<Button>(PartToEnd);
            _loop = e.NameScope.Find<ToggleButton>(PartLoop);
            _frame = e.NameScope.Find<NumericBox>(PartFrame);
            if (_toStart != null) { _toStart.Click += OnToStart; }
            if (_stepBack != null) { _stepBack.Click += OnStepBack; }
            if (_playPause != null) { _playPause.Click += OnPlayPause; }
            if (_stepForward != null) { _stepForward.Click += OnStepForward; }
            if (_toEnd != null) { _toEnd.Click += OnToEnd; }
            if (_loop != null) { _loop.IsCheckedChanged += OnLoopChanged; }
            if (_frame != null) { _frame.ValueChanged += OnFrameChanged; }
            SyncRange();
            SyncFrame();
            SyncLoop();
        }

        private void Unhook()
        {
            if (_toStart != null) { _toStart.Click -= OnToStart; }
            if (_stepBack != null) { _stepBack.Click -= OnStepBack; }
            if (_playPause != null) { _playPause.Click -= OnPlayPause; }
            if (_stepForward != null) { _stepForward.Click -= OnStepForward; }
            if (_toEnd != null) { _toEnd.Click -= OnToEnd; }
            if (_loop != null) { _loop.IsCheckedChanged -= OnLoopChanged; }
            if (_frame != null) { _frame.ValueChanged -= OnFrameChanged; }
        }

        private void OnToStart(object? sender, RoutedEventArgs e) => MoveTo(RangeStart);
        private void OnToEnd(object? sender, RoutedEventArgs e) => MoveTo(RangeEnd);
        private void OnStepBack(object? sender, RoutedEventArgs e) => MoveTo(Playhead - 1);
        private void OnStepForward(object? sender, RoutedEventArgs e) => MoveTo(Playhead + 1);
        private void OnPlayPause(object? sender, RoutedEventArgs e) => IsPlaying = !IsPlaying;

        private void OnLoopChanged(object? sender, RoutedEventArgs e)
        {
            if (_syncing || _loop == null) { return; }
            IsLooping = _loop.IsChecked == true;
        }

        private void OnFrameChanged(object? sender, NumericValueChangedEventArgs e)
        {
            if (_syncing) { return; }
            MoveTo((long)Math.Round(e.NewValue));
        }

        /// <summary>ユーザー操作としての移動(範囲へクランプ・イベント発火)。</summary>
        public void MoveTo(long tick)
        {
            long lo = Math.Min(RangeStart, RangeEnd), hi = Math.Max(RangeStart, RangeEnd);
            tick = Math.Clamp(tick, lo, hi);
            long old = Playhead;
            if (old == tick) { SyncFrame(); return; }
            Playhead = tick;
            RaiseEvent(new PlayheadChangedEventArgs(PlayheadChangedEvent, old, tick));
        }

        private void SyncFrame()
        {
            if (_frame == null) { return; }
            _syncing = true;
            try { _frame.Value = Playhead; }
            finally { _syncing = false; }
        }

        private void SyncLoop()
        {
            if (_loop == null) { return; }
            _syncing = true;
            try { _loop.IsChecked = IsLooping; }
            finally { _syncing = false; }
        }

        private void SyncRange()
        {
            if (_frame == null) { return; }
            _frame.Minimum = Math.Min(RangeStart, RangeEnd);
            _frame.Maximum = Math.Max(RangeStart, RangeEnd);
        }
    }
}
