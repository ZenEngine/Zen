using System;
using System.Globalization;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Metadata;
using Avalonia.Controls.Primitives;
using Avalonia.VisualTree;
using Avalonia.Controls.Presenters;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Platform;

namespace ZenEditor.Controls
{
    /// <summary><see cref="NumericBox.ValueChanged"/> の引数(ユーザー操作による確定値)。</summary>
    public sealed class NumericValueChangedEventArgs : RoutedEventArgs
    {
        public NumericValueChangedEventArgs(RoutedEvent routedEvent, double oldValue, double newValue)
            : base(routedEvent)
        {
            OldValue = oldValue;
            NewValue = newValue;
        }

        public double OldValue { get; }
        public double NewValue { get; }
    }

    /// <summary>
    /// 数値入力(lookless)。横ドラッグでスクラブ、クリックで直接編集(四則演算可)、Up/Down・ホイールでステップ
    /// (Shift = ×10、Ctrl = ×0.1)、Enter 確定 / Esc 取消。アップダウンボタンやスライダは持たない。
    /// <para>
    /// スクラブの手触り(Unity/Blender 流):
    ///  - 1px の変化量 = <see cref="Increment"/> × max(1, √|開始値|)。小さい値は細かく、大きい値は粗く動く。
    ///    ドラッグ中の Shift = ×10(粗く)、Ctrl = ×0.1(細かく)。整数モードで Ctrl はさらに <see cref="Step"/> の倍数へ吸着。
    ///  - 値は「開始値 + 累積変位」で決める(毎ムーブの丸め誤差が溜まらず、修飾キーを途中で切り替えても安定)。
    ///  - カーソルは隠さない。画面端に達したら反対側へ巻く(無制限ドラッグ)。
    ///  - スクラブは soft range(<see cref="SoftMinimum"/>/<see cref="SoftMaximum"/>)で止まり、
    ///    入力/ステップは hard range(<see cref="Minimum"/>/<see cref="Maximum"/>)だけで止まる。
    /// </para>
    /// <para>
    /// 値(<see cref="Value"/>)と表示(<see cref="Text"/>)を分ける。<see cref="ValueChanged"/> は**ユーザー操作**でだけ
    /// 発火し、プログラムからの <see cref="Value"/> 代入はエコーしない(外部変更の再読込に安全)。
    /// 1 ジェスチャ(スクラブ 1 回・編集 1 回・キー 1 押下)は <see cref="EditStarted"/>/<see cref="EditEnded"/> で
    /// 括られる(ホストの Undo 集約用)。
    /// </para>
    /// <para>
    /// スライダ表示(UE の SSpinBox 流): 範囲が分かるとき(<see cref="SoftMinimum"/>/<see cref="SoftMaximum"/> が両方、
    /// 無ければ <see cref="Minimum"/>/<see cref="Maximum"/> が両方)は、箱の背景に値の割合ぶんの塗り(<c>PART_Fill</c>)を
    /// 出し、ドラッグは「箱の幅 = 範囲全体」の写像になる(√スケール無し・修飾キーは効く)。
    /// <see cref="IsSliderFillEnabled"/>=false で塗りもこの写像も無効(隣にグラデーション帯がある ColorView 等)。
    /// </para>
    /// <para>
    /// テンプレート部品: <c>PART_TextBox</c>(TextBox)。任意: <c>PART_Axis</c>(軸色の縦線。<see cref="AxisBrush"/> が
    /// null なら非表示)/<c>PART_Fill</c>(スライダの塗り。幅はコードが <see cref="SliderFraction"/> から決める)。
    /// 擬似クラス: <c>:editing</c>(直接編集中)/<c>:scrubbing</c>(ドラッグ中)/
    /// <c>:invalid</c>(編集中の文字列が評価不能)/<c>:unset</c>(値未確定 = プレースホルダ表示)/
    /// <c>:slider</c>(<see cref="HasSliderRange"/>)。
    /// </para>
    /// </summary>
    [TemplatePart(PartTextBox, typeof(TextBox))]
    [TemplatePart(PartFill, typeof(Border), IsRequired = false)]
    [PseudoClasses(":editing", ":scrubbing", ":invalid", ":unset", ":slider")]
    public class NumericBox : TemplatedControl
    {
        public const string PartTextBox = "PART_TextBox";
        public const string PartFill = "PART_Fill";

        public static readonly StyledProperty<double> ValueProperty =
            AvaloniaProperty.Register<NumericBox, double>(nameof(Value),
                defaultBindingMode: Avalonia.Data.BindingMode.TwoWay);

        /// <summary>1px ドラッグあたりの値変化量(スクラブ速度)。</summary>
        public static readonly StyledProperty<double> IncrementProperty =
            AvaloniaProperty.Register<NumericBox, double>(nameof(Increment), 0.1);

        /// <summary>Up/Down キー 1 押下の変化量(Shift で ×10、Ctrl で ×0.1)。</summary>
        public static readonly StyledProperty<double> StepProperty =
            AvaloniaProperty.Register<NumericBox, double>(nameof(Step), 1.0);

        public static readonly StyledProperty<double?> MinimumProperty =
            AvaloniaProperty.Register<NumericBox, double?>(nameof(Minimum));

        public static readonly StyledProperty<double?> MaximumProperty =
            AvaloniaProperty.Register<NumericBox, double?>(nameof(Maximum));

        /// <summary>スクラブで止まる下限(soft)。未指定なら <see cref="Minimum"/>。入力/ステップはこれを超えられる。</summary>
        public static readonly StyledProperty<double?> SoftMinimumProperty =
            AvaloniaProperty.Register<NumericBox, double?>(nameof(SoftMinimum));

        /// <summary>スクラブで止まる上限(soft)。未指定なら <see cref="Maximum"/>。入力/ステップはこれを超えられる。</summary>
        public static readonly StyledProperty<double?> SoftMaximumProperty =
            AvaloniaProperty.Register<NumericBox, double?>(nameof(SoftMaximum));

        /// <summary>表示の書式(<see cref="double.ToString(string, IFormatProvider)"/>・不変カルチャ)。</summary>
        public static readonly StyledProperty<string> FormatStringProperty =
            AvaloniaProperty.Register<NumericBox, string>(nameof(FormatString), DefaultFormat);

        /// <summary>既定の書式: 小数は最低 1 桁・末尾の 0 は省く(1.0 / 2.3 / 0.6667)。整数モードは "0"。</summary>
        public const string DefaultFormat = "0.0###";

        /// <summary>整数モード(確定値を丸め、既定書式 "0")。</summary>
        public static readonly StyledProperty<bool> IsIntegerProperty =
            AvaloniaProperty.Register<NumericBox, bool>(nameof(IsInteger));

        /// <summary>
        /// 読み取り専用(表示のみ)。クリック編集/スクラブ/Up・Down/ホイールの全ジェスチャを受け付けず、
        /// カーソルも矢印のまま。見た目(軸色ストライプ・書式)は編集可と同じ — 「編集できない Transform」の
        /// 表示に使う。IsEnabled=false と違い淡色化しない。
        /// </summary>
        public static readonly StyledProperty<bool> IsReadOnlyProperty =
            AvaloniaProperty.Register<NumericBox, bool>(nameof(IsReadOnly));

        /// <summary>値未確定(複数選択で割れている等)のときに表示するプレースホルダ。</summary>
        public static readonly StyledProperty<string?> PlaceholderTextProperty =
            AvaloniaProperty.Register<NumericBox, string?>(nameof(PlaceholderText));

        /// <summary>値未確定 = 数値を表示せずプレースホルダのみ。ユーザーが確定すると false に戻る。</summary>
        public static readonly StyledProperty<bool> IsValueUnsetProperty =
            AvaloniaProperty.Register<NumericBox, bool>(nameof(IsValueUnset));

        /// <summary>左端の軸色ストライプ(Vector の X/Y/Z 表示)。null なら描かない。</summary>
        public static readonly StyledProperty<IBrush?> AxisBrushProperty =
            AvaloniaProperty.Register<NumericBox, IBrush?>(nameof(AxisBrush));

        /// <summary>
        /// 範囲があるときにスライダ表示(背景の塗り + 幅=範囲のドラッグ写像)にするか。既定 true。
        /// 隣にグラデーション帯を持つ ColorView の行などは false にする。
        /// </summary>
        public static readonly StyledProperty<bool> IsSliderFillEnabledProperty =
            AvaloniaProperty.Register<NumericBox, bool>(nameof(IsSliderFillEnabled), true);

        /// <summary>スライダ表示中(範囲が決まり、かつ <see cref="IsSliderFillEnabled"/>)。擬似クラス :slider と同じ。</summary>
        public static readonly DirectProperty<NumericBox, bool> HasSliderRangeProperty =
            AvaloniaProperty.RegisterDirect<NumericBox, bool>(nameof(HasSliderRange), o => o.HasSliderRange);

        /// <summary>スライダ範囲内での値の位置(0..1・クランプ済み)。範囲が無ければ 0。</summary>
        public static readonly DirectProperty<NumericBox, double> SliderFractionProperty =
            AvaloniaProperty.RegisterDirect<NumericBox, double>(nameof(SliderFraction), o => o.SliderFraction);

        /// <summary>表示文字列(テンプレートの TextBox と双方向)。編集中以外は <see cref="Value"/> から導出。</summary>
        public static readonly DirectProperty<NumericBox, string> TextProperty =
            AvaloniaProperty.RegisterDirect<NumericBox, string>(nameof(Text), o => o.Text, (o, v) => o.Text = v);

        public static readonly DirectProperty<NumericBox, bool> IsEditingProperty =
            AvaloniaProperty.RegisterDirect<NumericBox, bool>(nameof(IsEditing), o => o.IsEditing);

        public static readonly DirectProperty<NumericBox, bool> IsScrubbingProperty =
            AvaloniaProperty.RegisterDirect<NumericBox, bool>(nameof(IsScrubbing), o => o.IsScrubbing);

        public static readonly DirectProperty<NumericBox, bool> HasAxisProperty =
            AvaloniaProperty.RegisterDirect<NumericBox, bool>(nameof(HasAxis), o => o.HasAxis);

        /// <summary>ユーザー操作で値が確定したとき(スクラブ中は 1px ごと)。</summary>
        public static readonly RoutedEvent<NumericValueChangedEventArgs> ValueChangedEvent =
            RoutedEvent.Register<NumericBox, NumericValueChangedEventArgs>(nameof(ValueChanged), RoutingStrategies.Bubble);

        /// <summary>編集ジェスチャ開始(スクラブ開始/編集モード入り/キー押下)。</summary>
        public static readonly RoutedEvent<RoutedEventArgs> EditStartedEvent =
            RoutedEvent.Register<NumericBox, RoutedEventArgs>(nameof(EditStarted), RoutingStrategies.Bubble);

        /// <summary>編集ジェスチャ終了(スクラブ終了/確定/取消)。</summary>
        public static readonly RoutedEvent<RoutedEventArgs> EditEndedEvent =
            RoutedEvent.Register<NumericBox, RoutedEventArgs>(nameof(EditEnded), RoutingStrategies.Bubble);

        public event EventHandler<NumericValueChangedEventArgs>? ValueChanged
        {
            add => AddHandler(ValueChangedEvent, value);
            remove => RemoveHandler(ValueChangedEvent, value);
        }

        public event EventHandler<RoutedEventArgs>? EditStarted
        {
            add => AddHandler(EditStartedEvent, value);
            remove => RemoveHandler(EditStartedEvent, value);
        }

        public event EventHandler<RoutedEventArgs>? EditEnded
        {
            add => AddHandler(EditEndedEvent, value);
            remove => RemoveHandler(EditEndedEvent, value);
        }

        private static readonly Cursor ScrubCursor = new(StandardCursorType.SizeWestEast);
        private static readonly Cursor EditCursor = new(StandardCursorType.Ibeam);

        /// <summary>画面端の巻き戻し判定の余白(px)と、反対側へ置き直すときの端からの距離(px)。</summary>
        private const int EdgeWrapMargin = 2;
        private const int EdgeWrapInset = 4;

        private TextBox? _textBox;
        private Border? _fill;
        private bool _hasSliderRange;
        private double _sliderFraction;
        private string _text = string.Empty;
        private bool _editing;
        private bool _scrubbing;
        private bool _pressed;
        private bool _syncingText;
        private Point _pressPoint;
        private double _scrubStartValue;  // スクラブ開始時の値(感度の基準・累積の起点)
        private double _scrubAccum;       // 修飾キー込みの累積変位(DIP)。値 = 開始値 + 累積 × 感度
        private double _scrubLastLocalX;  // 直前ムーブの control ローカル X(DIP)。画面端で巻いたら同量ずらす

        public NumericBox()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
            Focusable = true;
            Cursor = ScrubCursor;
            UpdateText();
            // 表示モードのクリック/ドラッグは内側の TextBox より先に(トンネルで)受け取る。
            AddHandler(PointerPressedEvent, OnPreviewPointerPressed, RoutingStrategies.Tunnel);
            AddHandler(KeyDownEvent, OnPreviewKeyDown, RoutingStrategies.Tunnel);
        }

        /// <summary><c>Themes/NumericBox.axaml</c> の ControlTheme。</summary>
        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(NumericBox), nameof(NumericBox));

        public double Value { get => GetValue(ValueProperty); set => SetValue(ValueProperty, value); }
        public double Increment { get => GetValue(IncrementProperty); set => SetValue(IncrementProperty, value); }
        public bool IsReadOnly { get => GetValue(IsReadOnlyProperty); set => SetValue(IsReadOnlyProperty, value); }
        public double Step { get => GetValue(StepProperty); set => SetValue(StepProperty, value); }
        public double? Minimum { get => GetValue(MinimumProperty); set => SetValue(MinimumProperty, value); }
        public double? Maximum { get => GetValue(MaximumProperty); set => SetValue(MaximumProperty, value); }
        public double? SoftMinimum { get => GetValue(SoftMinimumProperty); set => SetValue(SoftMinimumProperty, value); }
        public double? SoftMaximum { get => GetValue(SoftMaximumProperty); set => SetValue(SoftMaximumProperty, value); }
        public string FormatString { get => GetValue(FormatStringProperty); set => SetValue(FormatStringProperty, value); }
        public bool IsInteger { get => GetValue(IsIntegerProperty); set => SetValue(IsIntegerProperty, value); }
        public string? PlaceholderText { get => GetValue(PlaceholderTextProperty); set => SetValue(PlaceholderTextProperty, value); }
        public bool IsValueUnset { get => GetValue(IsValueUnsetProperty); set => SetValue(IsValueUnsetProperty, value); }
        public IBrush? AxisBrush { get => GetValue(AxisBrushProperty); set => SetValue(AxisBrushProperty, value); }
        public bool IsSliderFillEnabled { get => GetValue(IsSliderFillEnabledProperty); set => SetValue(IsSliderFillEnabledProperty, value); }

        /// <summary>スライダ表示中(範囲あり + <see cref="IsSliderFillEnabled"/>)。</summary>
        public bool HasSliderRange => _hasSliderRange;

        /// <summary>スライダ範囲内での値の位置(0..1)。</summary>
        public double SliderFraction => _sliderFraction;

        public string Text
        {
            get => _text;
            set
            {
                if (SetAndRaise(TextProperty, ref _text, value ?? string.Empty) && _editing && !_syncingText)
                {
                    PseudoClasses.Set(":invalid", !string.IsNullOrWhiteSpace(_text) && Evaluate(_text) == null);
                }
            }
        }

        /// <summary>直接編集中(テキスト入力)。</summary>
        public bool IsEditing => _editing;

        /// <summary>ドラッグでスクラブ中。</summary>
        public bool IsScrubbing => _scrubbing;

        /// <summary>編集ジェスチャ中(直接編集 or スクラブ)。外部からの値更新はこの間スキップすること。</summary>
        public bool IsUserEditing => _editing || _scrubbing;

        public bool HasAxis => AxisBrush != null;

        /// <summary>編集モードへ入る(クリック相当)。</summary>
        public void BeginEdit()
        {
            if (_editing || IsReadOnly)
            {
                return;
            }
            SetEditing(true);
            Cursor = EditCursor;
            SyncText(IsValueUnset ? string.Empty : Format(Value));
            PseudoClasses.Set(":invalid", false);
            RaiseEvent(new RoutedEventArgs(EditStartedEvent));
            if (_textBox != null)
            {
                _textBox.Focus();
                _textBox.SelectAll();
            }
        }

        /// <summary>編集を確定する(Enter 相当)。評価不能なら元の値へ戻す。</summary>
        public void CommitEdit() => ExitEdit(commit: true);

        /// <summary>編集を取り消す(Esc 相当)。</summary>
        public void CancelEdit() => ExitEdit(commit: false);

        protected override void OnApplyTemplate(TemplateAppliedEventArgs e)
        {
            base.OnApplyTemplate(e);
            _textBox = e.NameScope.Find<TextBox>(PartTextBox);
            _fill = e.NameScope.Find<Border>(PartFill);
            if (_textBox != null)
            {
                _textBox.IsReadOnly = !_editing;
                _textBox.LostFocus += (_, _) => ExitEdit(commit: true);
                _textBox.SizeChanged += (_, _) => UpdateFillWidth();
                // TextBox のテンプレート(さらに内側の ScrollViewer のテンプレート)は遅れて実体化する。
                // TemplateApplied 時点では ScrollContentPresenter がまだ無いので、レイアウト後に当て直し、
                // 対象が見つかったら購読を外す(以後は編集/スライダ状態の切替時にだけ更新する)。
                _textBox.TemplateApplied += (_, _) => ApplyInnerChrome();
                EventHandler? onLayout = null;
                onLayout = (_, _) =>
                {
                    if (ApplyInnerChrome())
                    {
                        _textBox.LayoutUpdated -= onLayout;
                    }
                };
                _textBox.LayoutUpdated += onLayout;
                ApplyInnerChrome();
            }
            UpdateSlider();
        }

        /// <summary>
        /// 内側の TextBox テンプレート要素へ、Style より優先されるローカル値で状態を当てる:
        ///  - カーソル: 表示モードでは内側まで「ドラッグできる」左右矢印(Fluent は ScrollContentPresenter に
        ///    Style で IBeam を当てるため、親からの継承だけでは内側が I ビームのまま)。編集モードでは IBeam。
        ///  - 背景: スライダ表示中は TextBox の背景 Border(PART_BorderElement)を透明にして、後ろの塗りを見せる。
        ///    Fluent の :pointerover/:focus の背景 Setter も Style 優先度なので、ローカル値なら常に勝つ。
        /// </summary>
        private bool ApplyInnerChrome()
        {
            if (_textBox == null)
            {
                return false;
            }
            Cursor cursor = _editing ? EditCursor : IsReadOnly ? Cursor.Default : ScrubCursor;
            bool found = false;
            foreach (Visual v in _textBox.GetVisualDescendants())
            {
                if (v is InputElement el && (v is ScrollContentPresenter || v is TextPresenter || v is DockPanel))
                {
                    el.Cursor = cursor;
                    found |= v is ScrollContentPresenter;
                }
                if (v is Border { Name: "PART_BorderElement" } border)
                {
                    if (_hasSliderRange)
                    {
                        border.Background = Brushes.Transparent;
                    }
                    else
                    {
                        border.ClearValue(Border.BackgroundProperty);
                    }
                }
            }
            return found;
        }

        // ===== スライダ表示 =====

        /// <summary>スライダの範囲: soft が両方あればそれ、無ければ hard が両方あればそれ。</summary>
        private bool TryGetSliderRange(out double min, out double max)
        {
            if (SoftMinimum is { } smin && SoftMaximum is { } smax && smax > smin)
            {
                (min, max) = (smin, smax);
                return true;
            }
            if (Minimum is { } hmin && Maximum is { } hmax && hmax > hmin)
            {
                (min, max) = (hmin, hmax);
                return true;
            }
            (min, max) = (0, 0);
            return false;
        }

        /// <summary>HasSliderRange / SliderFraction / :slider / 塗りの幅を現在の値と範囲から更新する。</summary>
        private void UpdateSlider()
        {
            bool has = TryGetSliderRange(out double min, out double max) && IsSliderFillEnabled;
            double fraction = has ? Math.Clamp((Value - min) / (max - min), 0.0, 1.0) : 0.0;
            bool hadRange = _hasSliderRange;
            double oldFraction = _sliderFraction;
            _hasSliderRange = has;
            _sliderFraction = fraction;
            if (hadRange != has)
            {
                PseudoClasses.Set(":slider", has);
                RaisePropertyChanged(HasSliderRangeProperty, hadRange, has);
                ApplyInnerChrome();
            }
            if (oldFraction != fraction)
            {
                RaisePropertyChanged(SliderFractionProperty, oldFraction, fraction);
            }
            UpdateFillWidth();
        }

        /// <summary>
        /// 塗り(PART_Fill)を欄の外周から内側へ寄せる量(px)。枠 1px + 下地の隙間 1px。隙間に下地(暗)が
        /// 見えることで、枠と塗り(灰)の境界がはっきりする。位置もここから与える(テンプレートと二重に持たない)。
        /// </summary>
        public const double FillInset = 2.0;

        /// <summary>塗り(PART_Fill)の幅 = 割合 × TextBox の内側幅(<see cref="FillInset"/> ぶんを両側で除く)。</summary>
        private void UpdateFillWidth()
        {
            if (_fill == null)
            {
                return;
            }
            // 塗りは Canvas 内(測定不参加)なので位置・幅・高さを実寸から与える。
            Canvas.SetLeft(_fill, FillInset);
            Canvas.SetTop(_fill, FillInset);
            double inner = _textBox != null ? Math.Max(0, _textBox.Bounds.Width - FillInset * 2) : 0;
            _fill.Width = _hasSliderRange ? inner * _sliderFraction : 0;
            _fill.Height = _textBox != null ? Math.Max(0, _textBox.Bounds.Height - FillInset * 2) : 0;
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == ValueProperty || change.Property == FormatStringProperty
                || change.Property == IsValueUnsetProperty || change.Property == IsIntegerProperty)
            {
                if (change.Property == IsValueUnsetProperty)
                {
                    PseudoClasses.Set(":unset", IsValueUnset);
                }
                if (!_editing)
                {
                    UpdateText();
                }
                if (change.Property == ValueProperty)
                {
                    UpdateSlider();
                }
            }
            else if (change.Property == AxisBrushProperty)
            {
                RaisePropertyChanged(HasAxisProperty, change.OldValue != null, HasAxis);
            }
            else if (change.Property == MinimumProperty || change.Property == MaximumProperty
                || change.Property == SoftMinimumProperty || change.Property == SoftMaximumProperty
                || change.Property == IsSliderFillEnabledProperty)
            {
                UpdateSlider();
            }
        }

        // ===== 値 =====

        private string Format(double v) =>
            v.ToString(IsInteger && FormatString == DefaultFormat ? "0" : FormatString, CultureInfo.InvariantCulture);

        private void UpdateText() => SyncText(IsValueUnset ? string.Empty : Format(Value));

        private void SyncText(string text)
        {
            _syncingText = true;
            try
            {
                Text = text;
            }
            finally
            {
                _syncingText = false;
            }
        }

        private double Clamp(double v)
        {
            if (IsInteger)
            {
                v = Math.Round(v);
            }
            if (Minimum is { } min && v < min) v = min;
            if (Maximum is { } max && v > max) v = max;
            return v;
        }

        /// <summary>スクラブ用の範囲: soft range(未指定なら hard range)。</summary>
        private double ClampSoft(double v)
        {
            if ((SoftMinimum ?? Minimum) is { } min && v < min) v = min;
            if ((SoftMaximum ?? Maximum) is { } max && v > max) v = max;
            return v;
        }

        /// <summary>修飾キーの倍率(Shift ×10・Ctrl ×0.1・両方 ×1)。スクラブ/ステップ/ホイールで共通。</summary>
        private static double ModifierMultiplier(KeyModifiers modifiers)
        {
            double mul = 1.0;
            if (modifiers.HasFlag(KeyModifiers.Shift)) mul *= 10;
            if (modifiers.HasFlag(KeyModifiers.Control)) mul *= 0.1;
            return mul;
        }

        /// <summary>ユーザー操作の確定値を反映し <see cref="ValueChanged"/> を発火する。</summary>
        private void Commit(double v)
        {
            v = Clamp(v);
            double old = Value;
            SetCurrentValue(IsValueUnsetProperty, false);
            SetCurrentValue(ValueProperty, v);
            if (!_editing)
            {
                UpdateText();
            }
            RaiseEvent(new NumericValueChangedEventArgs(ValueChangedEvent, old, v));
        }

        private void SetEditing(bool editing)
        {
            if (_editing == editing)
            {
                return;
            }
            bool old = _editing;
            _editing = editing;
            if (_textBox != null)
            {
                _textBox.IsReadOnly = !editing;
            }
            PseudoClasses.Set(":editing", editing);
            RaisePropertyChanged(IsEditingProperty, old, editing);
            ApplyInnerChrome();
        }

        private void SetScrubbing(bool scrubbing)
        {
            if (_scrubbing == scrubbing)
            {
                return;
            }
            bool old = _scrubbing;
            _scrubbing = scrubbing;
            PseudoClasses.Set(":scrubbing", scrubbing);
            RaisePropertyChanged(IsScrubbingProperty, old, scrubbing);
        }

        private void ExitEdit(bool commit)
        {
            if (!_editing)
            {
                return;
            }
            SetEditing(false);
            Cursor = ScrubCursor;
            PseudoClasses.Set(":invalid", false);
            if (commit && Evaluate(Text) is { } result)
            {
                Commit(result);
            }
            else
            {
                UpdateText(); // 失効した入力は元に戻す
            }
            RaiseEvent(new RoutedEventArgs(EditEndedEvent));
        }

        // ===== ポインタ: ドラッグ=スクラブ / クリック=編集 =====

        private void OnPreviewPointerPressed(object? sender, PointerPressedEventArgs e)
        {
            if (IsReadOnly)
            {
                e.Handled = true; // 表示のみ: キャレット配置も編集モードも起こさない
                return;
            }
            if (_editing || !e.GetCurrentPoint(this).Properties.IsLeftButtonPressed)
            {
                return; // 編集中は TextBox に任せる(キャレット配置・選択)
            }
            _pressed = true;
            SetScrubbing(false);
            _pressPoint = e.GetPosition(this);
            e.Pointer.Capture(this);
            e.Handled = true; // 既定のキャレット配置を抑止(クリック確定時に編集へ)
        }

        protected override void OnPointerMoved(PointerEventArgs e)
        {
            if (!_pressed || _editing)
            {
                base.OnPointerMoved(e);
                return;
            }
            Point local = e.GetPosition(this);
            double x = local.X;
            if (!_scrubbing && Math.Abs(x - _pressPoint.X) > 4)
            {
                SetScrubbing(true);
                _scrubStartValue = Value;
                _scrubAccum = 0;
                _scrubLastLocalX = x;
                RaiseEvent(new RoutedEventArgs(EditStartedEvent));
            }
            if (_scrubbing)
            {
                double dx = x - _scrubLastLocalX;
                _scrubLastLocalX = x;
                if (dx != 0)
                {
                    // 修飾キーは「その区間の変位」に掛ける(途中で切り替えても値が跳ばない)。
                    _scrubAccum += dx * ModifierMultiplier(e.KeyModifiers);
                    double sensitivity;
                    if (_hasSliderRange && TryGetSliderRange(out double rmin, out double rmax))
                    {
                        // スライダ表示中: 箱の幅 = 範囲全体(√スケール無し)。UE の SSpinBox と同じ写像。
                        double width = _textBox?.Bounds.Width ?? Bounds.Width;
                        sensitivity = (rmax - rmin) / Math.Max(1.0, width);
                    }
                    else
                    {
                        sensitivity = Increment * Math.Max(1.0, Math.Sqrt(Math.Abs(_scrubStartValue)));
                    }
                    double v = _scrubStartValue + (_scrubAccum * sensitivity);
                    if (IsInteger && e.KeyModifiers.HasFlag(KeyModifiers.Control))
                    {
                        double snap = Math.Max(1, Math.Round(Step)); // 整数 + Ctrl = Step の倍数へ吸着
                        v = Math.Round(v / snap) * snap;
                    }
                    Commit(ClampSoft(v));
                }
                WrapAtScreenEdge(local);
            }
            e.Handled = true;
        }

        /// <summary>
        /// 画面端に達したら反対側へ巻く(Unity の SetWantsMouseJumping / Blender と同じ)。カーソルは見えたまま。
        /// 巻いた分だけ直前 X をずらし、次のムーブの変位が連続するようにする。非 Windows は何もしない。
        /// </summary>
        private void WrapAtScreenEdge(Point local)
        {
            if (!CursorWarp.IsSupported)
            {
                return;
            }
            TopLevel? top = TopLevel.GetTopLevel(this);
            if (top == null)
            {
                return;
            }
            PixelPoint screen = this.PointToScreen(local);
            Screen? display = top.Screens?.ScreenFromPoint(screen);
            if (display == null)
            {
                return;
            }
            PixelRect bounds = display.Bounds;
            int targetX;
            if (screen.X <= bounds.X + EdgeWrapMargin)
            {
                targetX = bounds.Right - 1 - EdgeWrapInset;
            }
            else if (screen.X >= bounds.Right - 1 - EdgeWrapMargin)
            {
                targetX = bounds.X + EdgeWrapInset;
            }
            else
            {
                return;
            }
            CursorWarp.To(new PixelPoint(targetX, screen.Y));
            _scrubLastLocalX += (targetX - screen.X) / top.RenderScaling; // 巻いた分は変位として数えない
        }

        /// <summary>
        /// ツリーから外れる時点で開いているジェスチャを必ず閉じる。編集中の箱がパネルの作り直しで捨てられると、
        /// フォーカス喪失が来る保証は無く(埋め込みネイティブ窓のクリックは Avalonia のフォーカスを動かさない)、
        /// EditStarted だけ出して EditEnded が出ない = ホストの Undo スコープが開いたまま残る。
        /// </summary>
        protected override void OnDetachedFromVisualTree(VisualTreeAttachmentEventArgs e)
        {
            base.OnDetachedFromVisualTree(e);
            ExitEdit(commit: true);
            if (_scrubbing)
            {
                _pressed = false;
                SetScrubbing(false);
                RaiseEvent(new RoutedEventArgs(EditEndedEvent));
            }
        }

        protected override void OnPointerReleased(PointerReleasedEventArgs e)
        {
            if (!_pressed)
            {
                base.OnPointerReleased(e);
                return;
            }
            _pressed = false;
            e.Pointer.Capture(null);
            if (_scrubbing)
            {
                SetScrubbing(false); // カーソルは見えたまま置いた位置に残す(戻さない)
                RaiseEvent(new RoutedEventArgs(EditEndedEvent));
            }
            else
            {
                BeginEdit(); // 動かさずに離した = クリック = 編集モード
            }
            e.Handled = true;
        }

        /// <summary>
        /// ホイール 1 ノッチ = <see cref="Step"/>(Shift ×10・Ctrl ×0.1)。詳細パネルのスクロールを奪わないよう、
        /// フォーカスがあるか Ctrl を押している時だけ反応する。ノッチごとに 1 ジェスチャ。
        /// </summary>
        protected override void OnPointerWheelChanged(PointerWheelEventArgs e)
        {
            if (IsReadOnly || (!IsKeyboardFocusWithin && !e.KeyModifiers.HasFlag(KeyModifiers.Control)))
            {
                base.OnPointerWheelChanged(e);
                return;
            }
            int notches = Math.Sign(e.Delta.Y);
            if (notches != 0)
            {
                StepBy(notches, e.KeyModifiers);
            }
            e.Handled = true;
        }

        // ===== キーボード =====

        private void OnPreviewKeyDown(object? sender, KeyEventArgs e)
        {
            switch (e.Key)
            {
                case Key.Enter when _editing:
                    ExitEdit(commit: true);
                    e.Handled = true;
                    break;
                case Key.Escape when _editing:
                    ExitEdit(commit: false);
                    e.Handled = true;
                    break;
                case Key.Up:
                case Key.Down:
                    StepBy(e.Key == Key.Up ? 1 : -1, e.KeyModifiers);
                    e.Handled = true;
                    break;
            }
        }

        /// <summary>Up/Down・ホイール 1 押下ぶんの変化(Shift ×10・Ctrl ×0.1)。1 押下 = 1 ジェスチャ。hard range で止まる。</summary>
        public void StepBy(int direction, KeyModifiers modifiers = KeyModifiers.None)
        {
            if (IsReadOnly)
            {
                return;
            }
            double step = Step * ModifierMultiplier(modifiers);
            if (IsInteger)
            {
                step = Math.Max(1, Math.Round(step));
            }
            double basis = _editing && Evaluate(Text) is { } typed ? typed : Value;
            bool wasEditing = _editing;
            RaiseEvent(new RoutedEventArgs(EditStartedEvent));
            Commit(basis + (direction * step));
            if (wasEditing)
            {
                SyncText(Format(Value)); // 編集中の文字列も追従させる(確定済みなので :invalid は消える)
                PseudoClasses.Set(":invalid", false);
                _textBox?.SelectAll();
            }
            RaiseEvent(new RoutedEventArgs(EditEndedEvent));
        }

        // ===== 四則演算(+ - * / と括弧、小数)対応の簡易評価器 =====

        /// <summary>入力文字列を評価する(評価不能なら null)。テストとホストから使えるよう公開。</summary>
        public static double? Evaluate(string? text)
        {
            if (string.IsNullOrWhiteSpace(text))
            {
                return null;
            }
            int pos = 0;
            try
            {
                double v = ParseExpr(text, ref pos);
                SkipWs(text, ref pos);
                return pos == text.Length ? v : (double?)null;
            }
            catch
            {
                return null;
            }
        }

        private static double ParseExpr(string s, ref int pos)
        {
            double v = ParseTerm(s, ref pos);
            while (true)
            {
                SkipWs(s, ref pos);
                if (pos < s.Length && (s[pos] == '+' || s[pos] == '-'))
                {
                    char op = s[pos++];
                    double r = ParseTerm(s, ref pos);
                    v = op == '+' ? v + r : v - r;
                }
                else
                {
                    return v;
                }
            }
        }

        private static double ParseTerm(string s, ref int pos)
        {
            double v = ParseFactor(s, ref pos);
            while (true)
            {
                SkipWs(s, ref pos);
                if (pos < s.Length && (s[pos] == '*' || s[pos] == '/'))
                {
                    char op = s[pos++];
                    double r = ParseFactor(s, ref pos);
                    v = op == '*' ? v * r : v / r;
                }
                else
                {
                    return v;
                }
            }
        }

        private static double ParseFactor(string s, ref int pos)
        {
            SkipWs(s, ref pos);
            if (pos >= s.Length)
            {
                throw new FormatException();
            }
            char c = s[pos];
            if (c == '+') { pos++; return ParseFactor(s, ref pos); }
            if (c == '-') { pos++; return -ParseFactor(s, ref pos); }
            if (c == '(')
            {
                pos++;
                double v = ParseExpr(s, ref pos);
                SkipWs(s, ref pos);
                if (pos >= s.Length || s[pos] != ')')
                {
                    throw new FormatException();
                }
                pos++;
                return v;
            }
            int start = pos;
            while (pos < s.Length && (char.IsDigit(s[pos]) || s[pos] == '.'))
            {
                pos++;
            }
            if (pos == start)
            {
                throw new FormatException();
            }
            return double.Parse(s.AsSpan(start, pos - start), CultureInfo.InvariantCulture);
        }

        private static void SkipWs(string s, ref int pos)
        {
            while (pos < s.Length && char.IsWhiteSpace(s[pos]))
            {
                pos++;
            }
        }
    }
}
