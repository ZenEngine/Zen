using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Metadata;
using Avalonia.Controls.Primitives;
using Avalonia.Interactivity;

namespace ZenEditor.Controls.Curves
{
    /// <summary>
    /// 選択キーの数値入力欄(lookless)。時刻・値・入側/出側の傾き(値/秒)を NumericBox で編集する。
    /// <list type="bullet">
    ///   <item>複数選択で値が揃っていない欄はプレースホルダ表示(<see cref="NumericBox.IsValueUnset"/>)。確定すると全キーへ同じ値が入る。</item>
    ///   <item>時刻の単位はビューの表示(<see cref="Timeline.TimeViewport.DisplayMode"/>)に合わせる: Seconds なら秒(小数)、
    ///   それ以外はフレーム(tick の整数)。欄は選択の**最も早いキー**の時刻で、入力するとそのキーがその時刻に来るよう選択全体を
    ///   ずらす(間隔は保つ。複数選択でも同じ。未選択キーに重なるなら動かさない = <see cref="CurveEditorState.MoveSelectedTimeTo"/>)。
    ///   NumericBox は式を受けるので、今の値に「+0.1」を足せば相対移動になる。</item>
    ///   <item>傾きの編集規則は <see cref="CurveEditorState.SetSelectedSlope"/>(Auto 系 → User 連動、Broken は片側)。</item>
    ///   <item>重み(秒)は重み付きタンジェントを持てるトラックのキーを選んでいるときだけ出す(<c>PART_WeightPanel</c>・擬似クラス
    ///   <c>:weightable</c>)。重み付きでない側はプレースホルダ表示で、数値を入れるとその側が重み付きになる
    ///   (<see cref="CurveEditorState.SetSelectedWeight"/>)。</item>
    ///   <item>1 回のスクラブ/入力は NumericBox の EditStarted/EditEnded を <see cref="CurveEditorState.BeginEditScope"/> で
    ///   括り直すので、ホストの Undo 集約はカーブビューの操作と同じ契約で受けられる。</item>
    /// </list>
    /// テンプレート部品: <c>PART_Time</c> / <c>PART_Value</c> / <c>PART_InSlope</c> / <c>PART_OutSlope</c> /
    /// <c>PART_InWeight</c> / <c>PART_OutWeight</c>(いずれも NumericBox・任意)+ <c>PART_WeightPanel</c>(重み欄の親・任意)。
    /// 擬似クラス: <c>:empty</c>(選択なし)/<c>:multi</c>(複数選択)/<c>:weightable</c>(重みを持てるキーを選択中)。
    /// </summary>
    [TemplatePart(PartTime, typeof(NumericBox), IsRequired = false)]
    [TemplatePart(PartValue, typeof(NumericBox), IsRequired = false)]
    [TemplatePart(PartInSlope, typeof(NumericBox), IsRequired = false)]
    [TemplatePart(PartOutSlope, typeof(NumericBox), IsRequired = false)]
    [TemplatePart(PartInWeight, typeof(NumericBox), IsRequired = false)]
    [TemplatePart(PartOutWeight, typeof(NumericBox), IsRequired = false)]
    [TemplatePart(PartWeightPanel, typeof(Control), IsRequired = false)]
    [PseudoClasses(":empty", ":multi", ":weightable")]
    public class CurveKeyInspector : TemplatedControl
    {
        public const string PartTime = "PART_Time";
        public const string PartValue = "PART_Value";
        public const string PartInSlope = "PART_InSlope";
        public const string PartOutSlope = "PART_OutSlope";
        public const string PartInWeight = "PART_InWeight";
        public const string PartOutWeight = "PART_OutWeight";
        public const string PartWeightPanel = "PART_WeightPanel";

        public static readonly StyledProperty<CurveEditorState?> StateProperty =
            AvaloniaProperty.Register<CurveKeyInspector, CurveEditorState?>(nameof(State));

        private CurveEditorState? _subscribed;
        private NumericBox? _time, _value, _in, _out, _inWeight, _outWeight;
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

        public NumericBox? TimeBox => _time;
        public NumericBox? ValueBox => _value;
        public NumericBox? InSlopeBox => _in;
        public NumericBox? OutSlopeBox => _out;
        public NumericBox? InWeightBox => _inWeight;
        public NumericBox? OutWeightBox => _outWeight;

        protected override void OnApplyTemplate(TemplateAppliedEventArgs e)
        {
            base.OnApplyTemplate(e);
            Unhook(_time); Unhook(_value); Unhook(_in); Unhook(_out); Unhook(_inWeight); Unhook(_outWeight);
            _time = e.NameScope.Find<NumericBox>(PartTime);
            _value = e.NameScope.Find<NumericBox>(PartValue);
            _in = e.NameScope.Find<NumericBox>(PartInSlope);
            _out = e.NameScope.Find<NumericBox>(PartOutSlope);
            _inWeight = e.NameScope.Find<NumericBox>(PartInWeight);
            _outWeight = e.NameScope.Find<NumericBox>(PartOutWeight);
            _weightPanel = e.NameScope.Find<Control>(PartWeightPanel);
            Hook(_time, OnTimeChanged);
            Hook(_value, OnValueChanged);
            Hook(_in, OnInChanged);
            Hook(_out, OnOutChanged);
            Hook(_inWeight, OnInWeightChanged);
            Hook(_outWeight, OnOutWeightChanged);
            Refresh();
        }

        private void Hook(NumericBox? box, EventHandler<NumericValueChangedEventArgs> handler)
        {
            if (box == null) { return; }
            box.ValueChanged += handler;
            box.EditStarted += OnBoxEditStarted;
            box.EditEnded += OnBoxEditEnded;
        }

        private void Unhook(NumericBox? box)
        {
            if (box == null) { return; }
            box.ValueChanged -= OnTimeChanged;
            box.ValueChanged -= OnValueChanged;
            box.ValueChanged -= OnInChanged;
            box.ValueChanged -= OnOutChanged;
            box.ValueChanged -= OnInWeightChanged;
            box.ValueChanged -= OnOutWeightChanged;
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

        private void OnTimeChanged(object? sender, NumericValueChangedEventArgs e)
        {
            if (_refreshing || State is not { } s) { return; }
            long tick = ShowsSeconds(s) ? s.Time.Rate.SecondsToTickRounded(e.NewValue) : (long)Math.Round(e.NewValue);
            if (!s.MoveSelectedTimeTo(tick))
            {
                Refresh(); // 動かせなかった(未選択キーと重なる)= 欄を今の時刻へ戻す
            }
        }

        /// <summary>時刻欄を秒で出すか(ビューが秒表示のとき)。それ以外はフレーム = tick。</summary>
        private static bool ShowsSeconds(CurveEditorState s) => s.Time.DisplayMode == Timeline.TimeDisplayMode.Seconds;

        /// <summary>時刻欄の単位(秒 / フレーム)に合わせて入力の刻みと書式を切り替える。</summary>
        private void ApplyTimeUnit(CurveEditorState s)
        {
            if (_time == null) { return; }
            bool seconds = ShowsSeconds(s);
            _time.SetCurrentValue(NumericBox.IsIntegerProperty, !seconds);
            _time.SetCurrentValue(NumericBox.FormatStringProperty, seconds ? "0.###" : NumericBox.DefaultFormat);
            _time.SetCurrentValue(NumericBox.StepProperty, seconds ? 0.1 : 1.0);
            _time.SetCurrentValue(NumericBox.IncrementProperty, seconds ? 0.005 : 0.25);
            ToolTip.SetTip(_time, seconds
                ? "Key time (seconds). With several keys selected, moves the earliest key here and keeps the spacing"
                : "Key time (frames). With several keys selected, moves the earliest key here and keeps the spacing");
        }

        private void OnValueChanged(object? sender, NumericValueChangedEventArgs e)
        {
            if (_refreshing) { return; }
            State?.SetSelectedValue(e.NewValue);
        }

        private void OnInChanged(object? sender, NumericValueChangedEventArgs e)
        {
            if (_refreshing) { return; }
            State?.SetSelectedSlope(inSide: true, e.NewValue);
        }

        private void OnOutChanged(object? sender, NumericValueChangedEventArgs e)
        {
            if (_refreshing) { return; }
            State?.SetSelectedSlope(inSide: false, e.NewValue);
        }

        private void OnInWeightChanged(object? sender, NumericValueChangedEventArgs e)
        {
            if (_refreshing) { return; }
            State?.SetSelectedWeight(inSide: true, e.NewValue);
        }

        private void OnOutWeightChanged(object? sender, NumericValueChangedEventArgs e)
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
                if (s == null || count == 0)
                {
                    Apply(_time, null, enabled: false);
                    Apply(_value, null, enabled: false);
                    Apply(_in, null, enabled: false);
                    Apply(_out, null, enabled: false);
                    Apply(_inWeight, null, enabled: false);
                    Apply(_outWeight, null, enabled: false);
                    return;
                }
                (_, double? value, double? tin, double? tout, _) = s.SelectedCommonValues();
                ApplyTimeUnit(s);
                long? earliest = s.SelectedEarliestTick();
                double? time = earliest is long t ? (ShowsSeconds(s) ? s.Time.Rate.TicksToSeconds(t) : t) : null;
                Apply(_time, time, enabled: true);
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

        private static void Apply(NumericBox? box, double? value, bool enabled)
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
