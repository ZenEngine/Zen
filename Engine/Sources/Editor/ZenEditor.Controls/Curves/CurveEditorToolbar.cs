using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Metadata;
using Avalonia.Controls.Primitives;
using Avalonia.Interactivity;
using ZenEditor.Controls.Timeline;

namespace ZenEditor.Controls.Curves
{
    /// <summary>
    /// カーブエディタの操作バー(lookless)。<see cref="State"/> の編集操作をボタンに並べる:
    /// <list type="bullet">
    ///   <item>変形ボックスの表示(<see cref="CurveEditorState.ShowTransformBox"/>)</item>
    ///   <item>スナップ: 時間(TimeViewport の SnapMode = Tick / None)・値(<see cref="CurveEditorState.ValueSnapStep"/> + 刻み)・
    ///   キー/再生ヘッドへの吸着(<see cref="CurveEditorState.SnapToKeys"/>)</item>
    ///   <item>整列 / 等間隔 / 接線操作(ドロップダウン。中身はコードで組む)</item>
    ///   <item>Retime: 倍率 + 基点 + 適用</item>
    /// </list>
    /// 選択が変わるとボタンの有効/無効を更新する。
    /// テンプレート部品(いずれも任意): <c>PART_TransformBox</c> / <c>PART_TimeSnap</c> / <c>PART_ValueSnap</c> / <c>PART_KeySnap</c>
    /// (ToggleButton)、<c>PART_ValueSnapStep</c> / <c>PART_RetimeFactor</c>(NumericBox)、<c>PART_RetimePivot</c>(ComboBox)、
    /// <c>PART_Align</c> / <c>PART_Distribute</c> / <c>PART_Tangents</c> / <c>PART_Retime</c>(Button)。
    /// </summary>
    [TemplatePart(PartTransformBox, typeof(ToggleButton), IsRequired = false)]
    [TemplatePart(PartTimeSnap, typeof(ToggleButton), IsRequired = false)]
    [TemplatePart(PartValueSnap, typeof(ToggleButton), IsRequired = false)]
    [TemplatePart(PartValueSnapStep, typeof(NumericBox), IsRequired = false)]
    [TemplatePart(PartKeySnap, typeof(ToggleButton), IsRequired = false)]
    [TemplatePart(PartAlign, typeof(Button), IsRequired = false)]
    [TemplatePart(PartDistribute, typeof(Button), IsRequired = false)]
    [TemplatePart(PartTangents, typeof(Button), IsRequired = false)]
    [TemplatePart(PartRetimeFactor, typeof(NumericBox), IsRequired = false)]
    [TemplatePart(PartRetimePivot, typeof(ComboBox), IsRequired = false)]
    [TemplatePart(PartRetime, typeof(Button), IsRequired = false)]
    public class CurveEditorToolbar : TemplatedControl
    {
        public const string PartTransformBox = "PART_TransformBox";
        public const string PartTimeSnap = "PART_TimeSnap";
        public const string PartValueSnap = "PART_ValueSnap";
        public const string PartValueSnapStep = "PART_ValueSnapStep";
        public const string PartKeySnap = "PART_KeySnap";
        public const string PartAlign = "PART_Align";
        public const string PartDistribute = "PART_Distribute";
        public const string PartTangents = "PART_Tangents";
        public const string PartRetimeFactor = "PART_RetimeFactor";
        public const string PartRetimePivot = "PART_RetimePivot";
        public const string PartRetime = "PART_Retime";

        public static readonly StyledProperty<CurveEditorState?> StateProperty =
            AvaloniaProperty.Register<CurveEditorToolbar, CurveEditorState?>(nameof(State));

        /// <summary>値スナップを入れたときの既定の刻み。</summary>
        public const double DefaultValueSnapStep = 0.1;

        private CurveEditorState? _subscribed;
        private ToggleButton? _transformBox, _timeSnap, _valueSnap, _keySnap;
        private NumericBox? _valueSnapStep, _retimeFactor;
        private ComboBox? _retimePivot;
        private Button? _align, _distribute, _tangents, _retime;
        private bool _refreshing;

        static CurveEditorToolbar()
        {
            StateProperty.Changed.AddClassHandler<CurveEditorToolbar>((c, e) => c.OnStateChanged(e));
        }

        public CurveEditorToolbar()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
        }

        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(CurveEditorToolbar), nameof(CurveEditorToolbar));

        public CurveEditorState? State { get => GetValue(StateProperty); set => SetValue(StateProperty, value); }

        public ToggleButton? TransformBoxToggle => _transformBox;
        public ToggleButton? TimeSnapToggle => _timeSnap;
        public ToggleButton? ValueSnapToggle => _valueSnap;
        public NumericBox? ValueSnapStepBox => _valueSnapStep;
        public ToggleButton? KeySnapToggle => _keySnap;
        public Button? AlignButton => _align;
        public Button? DistributeButton => _distribute;
        public Button? TangentsButton => _tangents;
        public NumericBox? RetimeFactorBox => _retimeFactor;
        public ComboBox? RetimePivotBox => _retimePivot;
        public Button? RetimeButton => _retime;

        protected override void OnApplyTemplate(TemplateAppliedEventArgs e)
        {
            base.OnApplyTemplate(e);
            Unhook();
            _transformBox = e.NameScope.Find<ToggleButton>(PartTransformBox);
            _timeSnap = e.NameScope.Find<ToggleButton>(PartTimeSnap);
            _valueSnap = e.NameScope.Find<ToggleButton>(PartValueSnap);
            _valueSnapStep = e.NameScope.Find<NumericBox>(PartValueSnapStep);
            _keySnap = e.NameScope.Find<ToggleButton>(PartKeySnap);
            _align = e.NameScope.Find<Button>(PartAlign);
            _distribute = e.NameScope.Find<Button>(PartDistribute);
            _tangents = e.NameScope.Find<Button>(PartTangents);
            _retimeFactor = e.NameScope.Find<NumericBox>(PartRetimeFactor);
            _retimePivot = e.NameScope.Find<ComboBox>(PartRetimePivot);
            _retime = e.NameScope.Find<Button>(PartRetime);

            if (_transformBox != null) { _transformBox.IsCheckedChanged += OnTogglesChanged; }
            if (_timeSnap != null) { _timeSnap.IsCheckedChanged += OnTogglesChanged; }
            if (_valueSnap != null) { _valueSnap.IsCheckedChanged += OnTogglesChanged; }
            if (_keySnap != null) { _keySnap.IsCheckedChanged += OnTogglesChanged; }
            if (_valueSnapStep != null)
            {
                if (_valueSnapStep.Value <= 0) { _valueSnapStep.Value = DefaultValueSnapStep; }
                _valueSnapStep.ValueChanged += OnValueSnapStepChanged;
            }
            if (_retimeFactor != null && _retimeFactor.Value <= 0) { _retimeFactor.Value = 1; }
            if (_retimePivot != null)
            {
                _retimePivot.ItemsSource = Enum.GetValues<RetimePivot>();
                _retimePivot.SelectedItem = RetimePivot.First;
            }
            if (_retime != null) { _retime.Click += OnRetimeClick; }
            if (_align != null) { _align.Click += OnDropDownClick; }
            if (_distribute != null) { _distribute.Click += OnDropDownClick; }
            if (_tangents != null) { _tangents.Click += OnDropDownClick; }
            Refresh();
        }

        private void Unhook()
        {
            if (_transformBox != null) { _transformBox.IsCheckedChanged -= OnTogglesChanged; }
            if (_timeSnap != null) { _timeSnap.IsCheckedChanged -= OnTogglesChanged; }
            if (_valueSnap != null) { _valueSnap.IsCheckedChanged -= OnTogglesChanged; }
            if (_keySnap != null) { _keySnap.IsCheckedChanged -= OnTogglesChanged; }
            if (_valueSnapStep != null) { _valueSnapStep.ValueChanged -= OnValueSnapStepChanged; }
            if (_retime != null) { _retime.Click -= OnRetimeClick; }
            if (_align != null) { _align.Click -= OnDropDownClick; }
            if (_distribute != null) { _distribute.Click -= OnDropDownClick; }
            if (_tangents != null) { _tangents.Click -= OnDropDownClick; }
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

        /// <summary>状態からトグルと有効/無効を読み直す。</summary>
        public void Refresh()
        {
            CurveEditorState? s = State;
            _refreshing = true;
            try
            {
                if (_transformBox != null) { _transformBox.IsChecked = s?.ShowTransformBox ?? false; }
                if (_timeSnap != null) { _timeSnap.IsChecked = s != null && s.Time.SnapMode != TimeSnapMode.None; }
                if (_valueSnap != null) { _valueSnap.IsChecked = s?.ValueSnapStep != null; }
                if (_keySnap != null) { _keySnap.IsChecked = s?.SnapToKeys ?? false; }
                int count = s?.Selection.Count ?? 0;
                SetEnabled(_align, count > 1);
                SetEnabled(_distribute, count > 2);
                SetEnabled(_tangents, count > 0);
                SetEnabled(_retime, count > 1);
                SetEnabled(_retimeFactor, count > 1);
                SetEnabled(_retimePivot, count > 1);
            }
            finally
            {
                _refreshing = false;
            }
        }

        private static void SetEnabled(Control? c, bool enabled)
        {
            if (c != null) { c.IsEnabled = enabled; }
        }

        private void OnTogglesChanged(object? sender, RoutedEventArgs e)
        {
            CurveEditorState? s = State;
            if (_refreshing || s == null) { return; }
            if (sender == _transformBox) { s.ShowTransformBox = _transformBox!.IsChecked == true; }
            else if (sender == _timeSnap) { s.Time.SnapMode = _timeSnap!.IsChecked == true ? TimeSnapMode.Tick : TimeSnapMode.None; }
            else if (sender == _keySnap) { s.SnapToKeys = _keySnap!.IsChecked == true; }
            else if (sender == _valueSnap) { s.ValueSnapStep = _valueSnap!.IsChecked == true ? CurrentValueSnapStep() : null; }
        }

        private void OnValueSnapStepChanged(object? sender, NumericValueChangedEventArgs e)
        {
            CurveEditorState? s = State;
            if (s?.ValueSnapStep != null) { s.ValueSnapStep = CurrentValueSnapStep(); }
        }

        private double CurrentValueSnapStep()
        {
            double v = _valueSnapStep?.Value ?? DefaultValueSnapStep;
            return v > 0 ? v : DefaultValueSnapStep;
        }

        private void OnRetimeClick(object? sender, RoutedEventArgs e) => ApplyRetime();

        /// <summary>Retime 欄の倍率と基点で、選択キーの時間を拡縮する。衝突で適用できなければ false。</summary>
        public bool ApplyRetime()
        {
            CurveEditorState? s = State;
            if (s == null) { return false; }
            double factor = _retimeFactor?.Value ?? 1;
            RetimePivot pivot = _retimePivot?.SelectedItem is RetimePivot p ? p : RetimePivot.First;
            return s.RetimeSelected(factor, pivot);
        }

        private void OnDropDownClick(object? sender, RoutedEventArgs e)
        {
            if (sender is not Button button || State is not { } s) { return; }
            MenuFlyout flyout = sender == _align ? BuildAlignMenu(s) : sender == _distribute ? BuildDistributeMenu(s) : BuildTangentMenu(s);
            flyout.ShowAt(button);
        }

        /// <summary>整列メニュー(テストとビューのコンテキストメニューと同じ操作)。</summary>
        public static MenuFlyout BuildAlignMenu(CurveEditorState s)
        {
            var f = new MenuFlyout();
            f.Items.Add(Item("Values to Min", () => s.AlignSelectedValues(ValueAlignMode.Min)));
            f.Items.Add(Item("Values to Max", () => s.AlignSelectedValues(ValueAlignMode.Max)));
            f.Items.Add(Item("Values to Average", () => s.AlignSelectedValues(ValueAlignMode.Average)));
            f.Items.Add(new Separator());
            f.Items.Add(Item("Times to Earliest", () => s.AlignSelectedTimes(TimeAlignMode.Earliest)));
            f.Items.Add(Item("Times to Latest", () => s.AlignSelectedTimes(TimeAlignMode.Latest)));
            return f;
        }

        public static MenuFlyout BuildDistributeMenu(CurveEditorState s)
        {
            var f = new MenuFlyout();
            f.Items.Add(Item("Times Evenly", s.DistributeSelectedTimes));
            f.Items.Add(Item("Values Along Time", s.DistributeSelectedValues));
            return f;
        }

        public static MenuFlyout BuildTangentMenu(CurveEditorState s)
        {
            var f = new MenuFlyout();
            foreach ((TangentMode m, string label) in new[]
            {
                (TangentMode.Auto, "Auto (monotone)"), (TangentMode.AutoSmooth, "Auto (smooth)"), (TangentMode.Flat, "Flat"),
                (TangentMode.User, "User (linked)"), (TangentMode.Broken, "Broken"),
            })
            {
                TangentMode v = m;
                f.Items.Add(Item(label, () => s.SetTangentModeOfSelected(v)));
            }
            f.Items.Add(new Separator());
            f.Items.Add(Item("Match to Primary Key", () => s.MatchTangentsToPrimary(), s.PrimaryKey != null && s.Selection.Count > 1));
            f.Items.Add(Item("Unify Broken Tangents", s.UnifyTangentsOfSelected));
            if (s.CanWeightSelected)
            {
                bool weighted = s.SelectedWeightedState == true;
                f.Items.Add(new MenuItem
                {
                    Header = "Weighted Tangents",
                    ToggleType = MenuItemToggleType.CheckBox,
                    IsChecked = weighted,
                    Command = new ActionCommand(() => s.SetWeightedOfSelected(!weighted)),
                });
                f.Items.Add(Item("Reset Weights", s.ResetWeightsOfSelected));
            }
            return f;
        }

        private static MenuItem Item(string header, Action run, bool enabled = true) =>
            new() { Header = header, Command = new ActionCommand(run), IsEnabled = enabled };

        private sealed class ActionCommand : System.Windows.Input.ICommand
        {
            private readonly Action _run;
            public ActionCommand(Action run) => _run = run;
            public event EventHandler? CanExecuteChanged { add { } remove { } }
            public bool CanExecute(object? parameter) => true;
            public void Execute(object? parameter) => _run();
        }
    }
}
