using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Metadata;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;

namespace ZenEditor.Controls.Tracks
{
    /// <summary>チャンネル(1 本のカーブ)の再生ヘッド位置でのキー状態。値欄の色とキーマークの形を決める。</summary>
    public enum ChannelKeyState
    {
        /// <summary>キーが 1 つも無い(静的な値)。</summary>
        None,
        /// <summary>キーはあるが、この時刻にはキーが無い(キー間の補間値)。</summary>
        Animated,
        /// <summary>この時刻にキーがある。</summary>
        Keyed,
        /// <summary>まとめ表示で、成分の一部だけにキーがある。</summary>
        Partial,
        /// <summary>手で変えたがまだキーに確定していない。</summary>
        Dirty,
    }

    /// <summary>
    /// シーケンサーの見出し列に並ぶ「チャンネルの値」。普通の数値欄ではなく:
    /// <list type="bullet">
    ///   <item>表示値は再生ヘッド位置でカーブを評価した値(ホストが <see cref="Value"/> を流し込む。再生ヘッドが動けば変わる)。</item>
    ///   <item>左のひし形 = キーマーク。中抜き(無し)/ 塗り(この時刻にキー)/ 半塗り(一部)。クリックで <see cref="KeyClicked"/>。</item>
    ///   <item>色で状態を示す(<see cref="KeyState"/> → 擬似クラス :keyed / :animated / :partial / :dirty)。</item>
    ///   <item>入力の形は <see cref="Kind"/>: 数値(ホットテキスト = 内蔵 <see cref="FloatBox"/>)/ トグル(クリックで On/Off)/
    ///   選択(クリックで <see cref="ChoiceNames"/> から選ぶ)。1 回の編集は <see cref="ValueEditStarted"/> → <see cref="ValueChanged"/>
    ///   (ライブ・複数回)→ <see cref="ValueEditEnded"/> で括る。確定先(その時刻のキー)はホストが決める。</item>
    /// </list>
    /// テンプレート部品: <c>PART_Key</c>(Button)/ <c>PART_Value</c>(FloatBox)/ <c>PART_Choice</c>(Button・トグルと選択の表示)。
    /// </summary>
    [TemplatePart(PartKey, typeof(Button), IsRequired = false)]
    [TemplatePart(PartValue, typeof(FloatBox), IsRequired = false)]
    [TemplatePart(PartChoice, typeof(Button), IsRequired = false)]
    [PseudoClasses(":keyed", ":animated", ":partial", ":dirty", ":editing", ":toggle", ":choice", ":on")]
    public class ChannelValueBox : TemplatedControl
    {
        public const string PartKey = "PART_Key";
        public const string PartValue = "PART_Value";
        public const string PartChoice = "PART_Choice";

        public static readonly StyledProperty<double> ValueProperty =
            AvaloniaProperty.Register<ChannelValueBox, double>(nameof(Value));

        public static readonly StyledProperty<ChannelKeyState> KeyStateProperty =
            AvaloniaProperty.Register<ChannelValueBox, ChannelKeyState>(nameof(KeyState));

        public static readonly StyledProperty<ChannelValueKind> KindProperty =
            AvaloniaProperty.Register<ChannelValueBox, ChannelValueKind>(nameof(Kind));

        public static readonly StyledProperty<IReadOnlyList<string>?> ChoiceNamesProperty =
            AvaloniaProperty.Register<ChannelValueBox, IReadOnlyList<string>?>(nameof(ChoiceNames));

        public static readonly StyledProperty<IReadOnlyList<double>?> ChoiceValuesProperty =
            AvaloniaProperty.Register<ChannelValueBox, IReadOnlyList<double>?>(nameof(ChoiceValues));

        public static readonly StyledProperty<IBrush?> AxisBrushProperty =
            AvaloniaProperty.Register<ChannelValueBox, IBrush?>(nameof(AxisBrush));

        public static readonly StyledProperty<string> FormatStringProperty =
            AvaloniaProperty.Register<ChannelValueBox, string>(nameof(FormatString), "0.###");

        public static readonly StyledProperty<double> IncrementProperty =
            AvaloniaProperty.Register<ChannelValueBox, double>(nameof(Increment), 0.01);

        public static readonly StyledProperty<bool> IsKeyButtonVisibleProperty =
            AvaloniaProperty.Register<ChannelValueBox, bool>(nameof(IsKeyButtonVisible), true);

        /// <summary>トグル / 選択のときの表示文字("On" / 項目名)。</summary>
        public static readonly DirectProperty<ChannelValueBox, string> ChoiceTextProperty =
            AvaloniaProperty.RegisterDirect<ChannelValueBox, string>(nameof(ChoiceText), o => o.ChoiceText);

        public static readonly RoutedEvent<RoutedEventArgs> ValueEditStartedEvent =
            RoutedEvent.Register<ChannelValueBox, RoutedEventArgs>(nameof(ValueEditStarted), RoutingStrategies.Bubble);

        public static readonly RoutedEvent<NumericValueChangedEventArgs<double>> ValueChangedEvent =
            RoutedEvent.Register<ChannelValueBox, NumericValueChangedEventArgs<double>>(nameof(ValueChanged), RoutingStrategies.Bubble);

        public static readonly RoutedEvent<RoutedEventArgs> ValueEditEndedEvent =
            RoutedEvent.Register<ChannelValueBox, RoutedEventArgs>(nameof(ValueEditEnded), RoutingStrategies.Bubble);

        public static readonly RoutedEvent<RoutedEventArgs> KeyClickedEvent =
            RoutedEvent.Register<ChannelValueBox, RoutedEventArgs>(nameof(KeyClicked), RoutingStrategies.Bubble);

        private Button? _key;
        private Button? _choice;
        private FloatBox? _value;
        private bool _syncing;
        private bool _editing;
        private string _choiceText = string.Empty;

        static ChannelValueBox()
        {
            ValueProperty.Changed.AddClassHandler<ChannelValueBox>((c, _) => { c.SyncValue(); c.SyncChoiceText(); });
            KeyStateProperty.Changed.AddClassHandler<ChannelValueBox>((c, _) => c.SyncState());
            KindProperty.Changed.AddClassHandler<ChannelValueBox>((c, _) => { c.SyncKind(); c.SyncChoiceText(); });
            ChoiceNamesProperty.Changed.AddClassHandler<ChannelValueBox>((c, _) => c.SyncChoiceText());
            ChoiceValuesProperty.Changed.AddClassHandler<ChannelValueBox>((c, _) => c.SyncChoiceText());
        }

        public ChannelValueBox()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
        }

        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(ChannelValueBox), nameof(ChannelValueBox));

        /// <summary>表示値。ホストが流し込む(編集中はユーザー入力が優先され、確定でホストへ返る)。</summary>
        public double Value { get => GetValue(ValueProperty); set => SetValue(ValueProperty, value); }
        public ChannelKeyState KeyState { get => GetValue(KeyStateProperty); set => SetValue(KeyStateProperty, value); }
        public ChannelValueKind Kind { get => GetValue(KindProperty); set => SetValue(KindProperty, value); }
        /// <summary>選択(<see cref="ChannelValueKind.Choice"/>)の項目名。</summary>
        public IReadOnlyList<string>? ChoiceNames { get => GetValue(ChoiceNamesProperty); set => SetValue(ChoiceNamesProperty, value); }
        /// <summary>項目名に対応する値(省略時は添字)。</summary>
        public IReadOnlyList<double>? ChoiceValues { get => GetValue(ChoiceValuesProperty); set => SetValue(ChoiceValuesProperty, value); }
        /// <summary>軸色の細い印(X/Y/Z)。null = 無し。</summary>
        public IBrush? AxisBrush { get => GetValue(AxisBrushProperty); set => SetValue(AxisBrushProperty, value); }
        public string FormatString { get => GetValue(FormatStringProperty); set => SetValue(FormatStringProperty, value); }
        /// <summary>スクラブ 1px あたりの変化量。</summary>
        public double Increment { get => GetValue(IncrementProperty); set => SetValue(IncrementProperty, value); }
        public bool IsKeyButtonVisible { get => GetValue(IsKeyButtonVisibleProperty); set => SetValue(IsKeyButtonVisibleProperty, value); }
        public string ChoiceText => _choiceText;

        /// <summary>ユーザー編集中(スクラブ / テキスト入力)。この間の <see cref="Value"/> 流し込みは無視される。</summary>
        public bool IsEditing => _editing;

        public FloatBox? ValueBox => _value;
        public Button? ChoiceButton => _choice;

        public event EventHandler<RoutedEventArgs> ValueEditStarted
        {
            add => AddHandler(ValueEditStartedEvent, value);
            remove => RemoveHandler(ValueEditStartedEvent, value);
        }

        /// <summary>ユーザー操作で値が変わった(スクラブ中は連続、テキスト / トグル / 選択は確定時)。</summary>
        public event EventHandler<NumericValueChangedEventArgs<double>> ValueChanged
        {
            add => AddHandler(ValueChangedEvent, value);
            remove => RemoveHandler(ValueChangedEvent, value);
        }

        public event EventHandler<RoutedEventArgs> ValueEditEnded
        {
            add => AddHandler(ValueEditEndedEvent, value);
            remove => RemoveHandler(ValueEditEndedEvent, value);
        }

        /// <summary>キーマークがクリックされた(ホストがキーを打つ / 消す)。</summary>
        public event EventHandler<RoutedEventArgs> KeyClicked
        {
            add => AddHandler(KeyClickedEvent, value);
            remove => RemoveHandler(KeyClickedEvent, value);
        }

        protected override void OnApplyTemplate(TemplateAppliedEventArgs e)
        {
            base.OnApplyTemplate(e);
            if (_key != null) { _key.Click -= OnKeyClick; }
            if (_choice != null) { _choice.Click -= OnChoiceClick; }
            if (_value != null)
            {
                _value.ValueChanged -= OnBoxValueChanged;
                _value.EditStarted -= OnBoxEditStarted;
                _value.EditEnded -= OnBoxEditEnded;
            }
            _key = e.NameScope.Find<Button>(PartKey);
            _choice = e.NameScope.Find<Button>(PartChoice);
            _value = e.NameScope.Find<FloatBox>(PartValue);
            if (_key != null) { _key.Click += OnKeyClick; }
            if (_choice != null) { _choice.Click += OnChoiceClick; }
            if (_value != null)
            {
                _value.ValueChanged += OnBoxValueChanged;
                _value.EditStarted += OnBoxEditStarted;
                _value.EditEnded += OnBoxEditEnded;
            }
            SyncValue();
            SyncState();
            SyncKind();
            SyncChoiceText();
        }

        private void OnKeyClick(object? sender, RoutedEventArgs e) => RaiseEvent(new RoutedEventArgs(KeyClickedEvent));

        private void OnChoiceClick(object? sender, RoutedEventArgs e)
        {
            switch (Kind)
            {
                case ChannelValueKind.Toggle:
                    CommitDiscrete(Value != 0 ? 0 : 1);
                    break;
                case ChannelValueKind.Choice:
                    OpenChoiceMenu();
                    break;
            }
        }

        private void OpenChoiceMenu()
        {
            IReadOnlyList<string>? names = ChoiceNames;
            if (names == null || names.Count == 0 || _choice == null) { return; }
            var items = new List<MenuItem>();
            for (int i = 0; i < names.Count; i++)
            {
                double v = ChoiceValueAt(i);
                var item = new MenuItem { Header = names[i], ToggleType = MenuItemToggleType.Radio, IsChecked = Math.Abs(v - Value) < 0.5 };
                item.Click += (_, _) => CommitDiscrete(v);
                items.Add(item);
            }
            var flyout = new MenuFlyout { ItemsSource = items, Placement = PlacementMode.BottomEdgeAlignedLeft };
            flyout.ShowAt(_choice);
        }

        /// <summary>トグル / 選択の確定(1 回の編集として Started → Changed → Ended)。</summary>
        public void CommitDiscrete(double value)
        {
            double old = Value;
            RaiseEvent(new RoutedEventArgs(ValueEditStartedEvent));
            SetCurrentValue(ValueProperty, value);
            RaiseEvent(new NumericValueChangedEventArgs<double>(ValueChangedEvent, old, value));
            RaiseEvent(new RoutedEventArgs(ValueEditEndedEvent));
        }

        private double ChoiceValueAt(int index)
        {
            IReadOnlyList<double>? values = ChoiceValues;
            return values != null && index < values.Count ? values[index] : index;
        }

        private void OnBoxEditStarted(object? sender, RoutedEventArgs e)
        {
            _editing = true;
            PseudoClasses.Set(":editing", true);
            RaiseEvent(new RoutedEventArgs(ValueEditStartedEvent));
        }

        private void OnBoxEditEnded(object? sender, RoutedEventArgs e)
        {
            _editing = false;
            PseudoClasses.Set(":editing", false);
            RaiseEvent(new RoutedEventArgs(ValueEditEndedEvent));
        }

        private void OnBoxValueChanged(object? sender, NumericValueChangedEventArgs<double> e)
        {
            if (_syncing) { return; }
            _syncing = true;
            try { SetCurrentValue(ValueProperty, e.NewValue); }
            finally { _syncing = false; }
            RaiseEvent(new NumericValueChangedEventArgs<double>(ValueChangedEvent, e.OldValue, e.NewValue));
        }

        private void SyncValue()
        {
            if (_value == null || _syncing || _editing) { return; }
            _syncing = true;
            try { _value.Value = Value; }
            finally { _syncing = false; }
        }

        private void SyncState()
        {
            ChannelKeyState s = KeyState;
            PseudoClasses.Set(":keyed", s == ChannelKeyState.Keyed);
            PseudoClasses.Set(":animated", s == ChannelKeyState.Animated);
            PseudoClasses.Set(":partial", s == ChannelKeyState.Partial);
            PseudoClasses.Set(":dirty", s == ChannelKeyState.Dirty);
        }

        private void SyncKind()
        {
            PseudoClasses.Set(":toggle", Kind == ChannelValueKind.Toggle);
            PseudoClasses.Set(":choice", Kind == ChannelValueKind.Choice);
        }

        private void SyncChoiceText()
        {
            string text = string.Empty;
            switch (Kind)
            {
                case ChannelValueKind.Toggle:
                    text = Value != 0 ? "On" : "Off";
                    PseudoClasses.Set(":on", Value != 0);
                    break;
                case ChannelValueKind.Choice:
                {
                    IReadOnlyList<string>? names = ChoiceNames;
                    text = "?";
                    if (names != null)
                    {
                        for (int i = 0; i < names.Count; i++)
                        {
                            if (Math.Abs(ChoiceValueAt(i) - Value) < 0.5) { text = names[i]; break; }
                        }
                    }
                    break;
                }
            }
            string old = _choiceText;
            _choiceText = text;
            RaisePropertyChanged(ChoiceTextProperty, old, text);
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            base.OnKeyDown(e);
            // K(編集中でなければ)= キーマーククリックと同じ。Space = トグル。
            if (e.Key == Key.K && !_editing)
            {
                RaiseEvent(new RoutedEventArgs(KeyClickedEvent));
                e.Handled = true;
            }
            else if (e.Key == Key.Space && Kind == ChannelValueKind.Toggle)
            {
                CommitDiscrete(Value != 0 ? 0 : 1);
                e.Handled = true;
            }
        }
    }
}
