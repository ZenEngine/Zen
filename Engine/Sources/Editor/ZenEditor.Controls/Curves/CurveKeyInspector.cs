using System;
using System.Numerics;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Metadata;
using Avalonia.Controls.Primitives;
using Avalonia.Interactivity;

namespace ZenEditor.Controls.Curves
{
    /// <summary>
    /// 選択キーの数値入力欄(lookless)。時刻・値・入側/出側の傾き(値/秒)を FloatBox で編集する。
    /// <list type="bullet">
    ///   <item>複数選択で値が揃っていない欄はプレースホルダ表示(<see cref="FloatBox.IsValueUnset"/>)。確定すると全キーへ同じ値が入る。</item>
    ///   <item>時刻の単位はビューの表示(<see cref="Timeline.TimeViewport.DisplayMode"/>)に合わせる: Seconds なら秒の欄(FloatBox)、
    ///   それ以外はフレームの欄(IntegerBox。tick の整数)を出す(もう片方は隠す)。欄は選択の**最も早いキー**の時刻で、入力するとそのキーがその時刻に来るよう選択全体を
    ///   ずらす(間隔は保つ。複数選択でも同じ。未選択キーに重なるなら動かさない = <see cref="CurveEditorState.MoveSelectedTimeTo"/>)。
    ///   欄は式を受けるので、今の値に「+0.1」を足せば相対移動になる。</item>
    ///   <item>傾きの編集規則は <see cref="CurveEditorState.SetSelectedSlope"/>(Auto 系 → User 連動、Broken は片側)。</item>
    ///   <item>重み(秒)は重み付きタンジェントを持てるトラックのキーを選んでいるときだけ出す(<c>PART_WeightPanel</c>・擬似クラス
    ///   <c>:weightable</c>)。重み付きでない側はプレースホルダ表示で、数値を入れるとその側が重み付きになる
    ///   (<see cref="CurveEditorState.SetSelectedWeight"/>)。</item>
    ///   <item>1 回のスクラブ/入力は FloatBox の EditStarted/EditEnded を <see cref="CurveEditorState.BeginEditScope"/> で
    ///   括り直すので、ホストの Undo 集約はカーブビューの操作と同じ契約で受けられる。</item>
    /// </list>
    /// テンプレート部品: <c>PART_TimeFrames</c>(IntegerBox)/ <c>PART_TimeSeconds</c> / <c>PART_Value</c> / <c>PART_InSlope</c> /
    /// <c>PART_OutSlope</c> / <c>PART_InWeight</c> / <c>PART_OutWeight</c>(FloatBox)。いずれも任意。
    /// + <c>PART_WeightPanel</c>(重み欄の親・任意)。
    /// 擬似クラス: <c>:empty</c>(選択なし)/<c>:multi</c>(複数選択)/<c>:weightable</c>(重みを持てるキーを選択中)。
    /// </summary>
    [TemplatePart(PartTimeFrames, typeof(IntegerBox), IsRequired = false)]
    [TemplatePart(PartTimeSeconds, typeof(FloatBox), IsRequired = false)]
    [TemplatePart(PartValue, typeof(FloatBox), IsRequired = false)]
    [TemplatePart(PartInSlope, typeof(FloatBox), IsRequired = false)]
    [TemplatePart(PartOutSlope, typeof(FloatBox), IsRequired = false)]
    [TemplatePart(PartInWeight, typeof(FloatBox), IsRequired = false)]
    [TemplatePart(PartOutWeight, typeof(FloatBox), IsRequired = false)]
    [TemplatePart(PartWeightPanel, typeof(Control), IsRequired = false)]
    [PseudoClasses(":empty", ":multi", ":weightable")]
    public class CurveKeyInspector : TemplatedControl
    {
        public const string PartTimeFrames = "PART_TimeFrames";
        public const string PartTimeSeconds = "PART_TimeSeconds";
        public const string PartValue = "PART_Value";
        public const string PartInSlope = "PART_InSlope";
        public const string PartOutSlope = "PART_OutSlope";
        public const string PartInWeight = "PART_InWeight";
        public const string PartOutWeight = "PART_OutWeight";
        public const string PartWeightPanel = "PART_WeightPanel";

        public static readonly StyledProperty<CurveEditorState?> StateProperty =
            AvaloniaProperty.Register<CurveKeyInspector, CurveEditorState?>(nameof(State));

        private CurveEditorState? _subscribed;
        private IntegerBox? _timeFrames;
        private FloatBox? _timeSeconds, _value, _in, _out, _inWeight, _outWeight;
        private Control? _weightPanel;
        private IDisposable? _editScope;
        private bool _refreshing;

        static CurveKeyInspector()
        {
            StateProperty.Changed.AddClassHandler<CurveKeyInspector>((c, e) => c.OnStateChanged(e));
        }

        public CurveKeyInspector()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
            PseudoClasses.Set(":empty", true);
        }

        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(CurveKeyInspector), nameof(CurveKeyInspector));

        public CurveEditorState? State { get => GetValue(StateProperty); set => SetValue(StateProperty, value); }

        /// <summary>時刻のフレームの欄(ビューが秒表示でないときに出す)。</summary>
        public IntegerBox? TimeFramesBox => _timeFrames;

        /// <summary>時刻の秒の欄(ビューが秒表示のときに出す)。</summary>
        public FloatBox? TimeSecondsBox => _timeSeconds;

        /// <summary>今出している方の時刻の欄。</summary>
        public NumericBoxBase? TimeBox => State is { } s && ShowsSeconds(s) ? _timeSeconds : _timeFrames;
        public FloatBox? ValueBox => _value;
        public FloatBox? InSlopeBox => _in;
        public FloatBox? OutSlopeBox => _out;
        public FloatBox? InWeightBox => _inWeight;
        public FloatBox? OutWeightBox => _outWeight;

        protected override void OnApplyTemplate(TemplateAppliedEventArgs e)
        {
            base.OnApplyTemplate(e);
            Unhook(_timeFrames, OnTimeFramesChanged);
            foreach (FloatBox? box in new[] { _timeSeconds, _value, _in, _out, _inWeight, _outWeight })
            {
                Unhook(box, OnTimeSecondsChanged, OnValueChanged, OnInChanged, OnOutChanged, OnInWeightChanged, OnOutWeightChanged);
            }
            _timeFrames = e.NameScope.Find<IntegerBox>(PartTimeFrames);
            _timeSeconds = e.NameScope.Find<FloatBox>(PartTimeSeconds);
            _value = e.NameScope.Find<FloatBox>(PartValue);
            _in = e.NameScope.Find<FloatBox>(PartInSlope);
            _out = e.NameScope.Find<FloatBox>(PartOutSlope);
            _inWeight = e.NameScope.Find<FloatBox>(PartInWeight);
            _outWeight = e.NameScope.Find<FloatBox>(PartOutWeight);
            _weightPanel = e.NameScope.Find<Control>(PartWeightPanel);
            Hook(_timeFrames, OnTimeFramesChanged);
            Hook(_timeSeconds, OnTimeSecondsChanged);
            Hook(_value, OnValueChanged);
            Hook(_in, OnInChanged);
            Hook(_out, OnOutChanged);
            Hook(_inWeight, OnInWeightChanged);
            Hook(_outWeight, OnOutWeightChanged);
            Refresh();
        }

        private void Hook<T>(NumericBox<T>? box, EventHandler<NumericValueChangedEventArgs<T>> handler) where T : struct, INumber<T>
        {
            if (box == null) { return; }
            box.ValueChanged += handler;
            box.EditStarted += OnBoxEditStarted;
            box.EditEnded += OnBoxEditEnded;
        }

        private void Unhook<T>(NumericBox<T>? box, params EventHandler<NumericValueChangedEventArgs<T>>[] handlers)
            where T : struct, INumber<T>
        {
            if (box == null) { return; }
            foreach (EventHandler<NumericValueChangedEventArgs<T>> handler in handlers)
            {
                box.ValueChanged -= handler;
            }
            box.EditStarted -= OnBoxEditStarted;
            box.EditEnded -= OnBoxEditEnded;
        }

        private void OnStateChanged(AvaloniaPropertyChangedEventArgs e)
        {
            if (_subscribed != null)
            {
                _subscribed.SelectionChanged -= Refresh;
                _subscribed.Invalidated -= Refresh;
            }
            _subscribed = e.NewValue as CurveEditorState;
            if (_subscribed != null)
            {
                _subscribed.SelectionChanged += Refresh;
                _subscribed.Invalidated += Refresh;
            }
            Refresh();
        }

        private void OnBoxEditStarted(object? sender, RoutedEventArgs e)
        {
            _editScope?.Dispose();
            _editScope = State?.BeginEditScope();
        }

        private void OnBoxEditEnded(object? sender, RoutedEventArgs e)
        {
            _editScope?.Dispose();
            _editScope = null;
        }

        private void OnTimeFramesChanged(object? sender, NumericValueChangedEventArgs<long> e) => MoveSelectedTimeTo(e.NewValue);

        private void OnTimeSecondsChanged(object? sender, NumericValueChangedEventArgs<double> e)
        {
            if (State is { } s)
            {
                MoveSelectedTimeTo(s.Time.Rate.SecondsToTickRounded(e.NewValue));
            }
        }

        private void MoveSelectedTimeTo(long tick)
        {
            if (_refreshing || State is not { } s) { return; }
            if (!s.MoveSelectedTimeTo(tick))
            {
                Refresh(); // 動かせなかった(未選択キーと重なる)= 欄を今の時刻へ戻す
            }
        }

        /// <summary>時刻欄を秒で出すか(ビューが秒表示のとき)。それ以外はフレーム = tick。</summary>
        private static bool ShowsSeconds(CurveEditorState s) => s.Time.DisplayMode == Timeline.TimeDisplayMode.Seconds;

        /// <summary>時刻欄の単位(秒 / フレーム)に合わせて、出す欄を切り替える。</summary>
        private void ApplyTimeUnit(CurveEditorState? s)
        {
            bool seconds = s != null && ShowsSeconds(s);
            if (_timeFrames != null) { _timeFrames.IsVisible = !seconds; }
            if (_timeSeconds != null) { _timeSeconds.IsVisible = seconds; }
        }

        private void OnValueChanged(object? sender, NumericValueChangedEventArgs<double> e)
        {
            if (_refreshing) { return; }
            State?.SetSelectedValue(e.NewValue);
        }

        private void OnInChanged(object? sender, NumericValueChangedEventArgs<double> e)
        {
            if (_refreshing) { return; }
            State?.SetSelectedSlope(inSide: true, e.NewValue);
        }

        private void OnOutChanged(object? sender, NumericValueChangedEventArgs<double> e)
        {
            if (_refreshing) { return; }
            State?.SetSelectedSlope(inSide: false, e.NewValue);
        }

        private void OnInWeightChanged(object? sender, NumericValueChangedEventArgs<double> e)
        {
            if (_refreshing) { return; }
            State?.SetSelectedWeight(inSide: true, e.NewValue);
        }

        private void OnOutWeightChanged(object? sender, NumericValueChangedEventArgs<double> e)
        {
            if (_refreshing) { return; }
            State?.SetSelectedWeight(inSide: false, e.NewValue);
        }

        /// <summary>選択から欄を読み直す(ユーザー編集中の欄は触らない)。</summary>
        public void Refresh()
        {
            CurveEditorState? s = State;
            int count = s?.Selection.Count ?? 0;
            PseudoClasses.Set(":empty", count == 0);
            PseudoClasses.Set(":multi", count > 1);
            bool weightable = s != null && count > 0 && s.CanWeightSelected;
            PseudoClasses.Set(":weightable", weightable);
            if (_weightPanel != null) { _weightPanel.IsVisible = weightable; }
            _refreshing = true;
            try
            {
                ApplyTimeUnit(s);
                if (s == null || count == 0)
                {
                    Apply(_timeFrames, null, enabled: false);
                    Apply(_timeSeconds, null, enabled: false);
                    Apply(_value, null, enabled: false);
                    Apply(_in, null, enabled: false);
                    Apply(_out, null, enabled: false);
                    Apply(_inWeight, null, enabled: false);
                    Apply(_outWeight, null, enabled: false);
                    return;
                }
                (_, double? value, double? tin, double? tout, _) = s.SelectedCommonValues();
                long? earliest = s.SelectedEarliestTick();
                Apply(_timeFrames, earliest, enabled: true);
                Apply(_timeSeconds, earliest is long t ? s.Time.Rate.TicksToSeconds(t) : null, enabled: true);
                Apply(_value, value, enabled: true);
                Apply(_in, tin, enabled: true);
                Apply(_out, tout, enabled: true);
                (double? win, double? wout) = s.SelectedCommonWeights();
                Apply(_inWeight, win, enabled: weightable);
                Apply(_outWeight, wout, enabled: weightable);
            }
            finally
            {
                _refreshing = false;
            }
        }

        private static void Apply<T>(NumericBox<T>? box, T? value, bool enabled) where T : struct, INumber<T>
        {
            if (box == null || box.IsUserEditing) { return; }
            box.IsEnabled = enabled;
            if (value.HasValue)
            {
                box.IsValueUnset = false;
                if (box.Value != value.Value) { box.Value = value.Value; }
            }
            else
            {
                box.IsValueUnset = true;
            }
        }
    }
}
