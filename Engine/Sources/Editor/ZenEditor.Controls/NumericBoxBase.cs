using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Metadata;
using Avalonia.Controls.Presenters;
using Avalonia.Controls.Primitives;
using Avalonia.Input;
using Avalonia.Interactivity;
using Avalonia.Media;
using Avalonia.Platform;
using Avalonia.VisualTree;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 数値入力(lookless)の、値の型に依らない部分。横ドラッグでスクラブ、クリックで直接編集、Up/Down・ホイールでステップ
    /// (Shift = ×10、Ctrl = ×0.1)、Enter 確定 / Esc 取消。アップダウンボタンやスライダは持たない。
    /// 値・範囲・解析・書式は型ごとの <see cref="NumericBox{T}"/> が持ち、ここは見た目の状態とジェスチャだけを持つ。
    /// <para>
    /// スクラブの手触り(Unity/Blender 流): 値は「開始値 + 累積変位」で決める(毎ムーブの丸め誤差が溜まらず、修飾キーを途中で
    /// 切り替えても安定)。カーソルは隠さない。画面端に達したら反対側へ巻く(無制限ドラッグ)。
    /// </para>
    /// <para>
    /// 値と表示(<see cref="Text"/>)を分ける。値の変更の通知はユーザー操作でだけ出し、プログラムからの代入はエコーしない
    /// (外部変更の再読込に安全)。1 ジェスチャ(スクラブ 1 回・編集 1 回・キー 1 押下)は <see cref="EditStarted"/>/
    /// <see cref="EditEnded"/> で括られる(ホストの Undo 集約用)。
    /// </para>
    /// <para>
    /// スライダ表示(UE の SSpinBox 流): 範囲が分かるときは、箱の背景に値の割合ぶんの塗り(<c>PART_Fill</c>)を出し、
    /// ドラッグは「箱の幅 = 範囲全体」の写像になる。<see cref="IsSliderFillEnabled"/>=false で塗りもこの写像も無効。
    /// </para>
    /// <para>
    /// テンプレート部品: <c>PART_TextBox</c>(TextBox)。任意: <c>PART_Axis</c>(軸色の縦線。<see cref="AxisBrush"/> が
    /// null なら非表示)/<c>PART_Fill</c>(スライダの塗り。幅はコードが <see cref="SliderFraction"/> から決める)。
    /// 擬似クラス: <c>:editing</c> / <c>:scrubbing</c> / <c>:invalid</c>(編集中の文字列が評価不能)/
    /// <c>:unset</c>(値未確定 = プレースホルダ表示)/ <c>:slider</c>(<see cref="HasSliderRange"/>)。
    /// </para>
    /// </summary>
    [TemplatePart(PartTextBox, typeof(TextBox))]
    [TemplatePart(PartFill, typeof(Border), IsRequired = false)]
    [PseudoClasses(":editing", ":scrubbing", ":invalid", ":unset", ":slider")]
    public abstract class NumericBoxBase : TemplatedControl
    {
        public const string PartTextBox = "PART_TextBox";
        public const string PartFill = "PART_Fill";

        /// <summary>
        /// 読み取り専用(表示のみ)。クリック編集/スクラブ/Up・Down/ホイールの全ジェスチャを受け付けず、
        /// カーソルも矢印のまま。見た目(軸色ストライプ・書式)は編集可と同じ — 「編集できない Transform」の
        /// 表示に使う。IsEnabled=false と違い淡色化しない。
        /// </summary>
        public static readonly StyledProperty<bool> IsReadOnlyProperty =
            AvaloniaProperty.Register<NumericBoxBase, bool>(nameof(IsReadOnly));

        /// <summary>値未確定(複数選択で割れている等)のときに表示するプレースホルダ。</summary>
        public static readonly StyledProperty<string?> PlaceholderTextProperty =
            AvaloniaProperty.Register<NumericBoxBase, string?>(nameof(PlaceholderText));

        /// <summary>値未確定 = 数値を表示せずプレースホルダのみ。ユーザーが確定すると false に戻る。</summary>
        public static readonly StyledProperty<bool> IsValueUnsetProperty =
            AvaloniaProperty.Register<NumericBoxBase, bool>(nameof(IsValueUnset));

        /// <summary>左端の軸色ストライプ(Vector の X/Y/Z 表示)。null なら描かない。</summary>
        public static readonly StyledProperty<IBrush?> AxisBrushProperty =
            AvaloniaProperty.Register<NumericBoxBase, IBrush?>(nameof(AxisBrush));

        /// <summary>
        /// 範囲があるときにスライダ表示(背景の塗り + 幅=範囲のドラッグ写像)にするか。既定 true。
        /// 隣にグラデーション帯を持つ ColorView の行などは false にする。
        /// </summary>
        public static readonly StyledProperty<bool> IsSliderFillEnabledProperty =
            AvaloniaProperty.Register<NumericBoxBase, bool>(nameof(IsSliderFillEnabled), true);

        /// <summary>スライダ表示中(範囲が決まり、かつ <see cref="IsSliderFillEnabled"/>)。擬似クラス :slider と同じ。</summary>
        public static readonly DirectProperty<NumericBoxBase, bool> HasSliderRangeProperty =
            AvaloniaProperty.RegisterDirect<NumericBoxBase, bool>(nameof(HasSliderRange), o => o.HasSliderRange);

        /// <summary>スライダ範囲内での値の位置(0..1・クランプ済み)。範囲が無ければ 0。</summary>
        public static readonly DirectProperty<NumericBoxBase, double> SliderFractionProperty =
            AvaloniaProperty.RegisterDirect<NumericBoxBase, double>(nameof(SliderFraction), o => o.SliderFraction);

        /// <summary>表示文字列(テンプレートの TextBox と双方向)。編集中以外は値から導出。</summary>
        public static readonly DirectProperty<NumericBoxBase, string> TextProperty =
            AvaloniaProperty.RegisterDirect<NumericBoxBase, string>(nameof(Text), o => o.Text, (o, v) => o.Text = v);

        public static readonly DirectProperty<NumericBoxBase, bool> IsEditingProperty =
            AvaloniaProperty.RegisterDirect<NumericBoxBase, bool>(nameof(IsEditing), o => o.IsEditing);

        public static readonly DirectProperty<NumericBoxBase, bool> IsScrubbingProperty =
            AvaloniaProperty.RegisterDirect<NumericBoxBase, bool>(nameof(IsScrubbing), o => o.IsScrubbing);

        public static readonly DirectProperty<NumericBoxBase, bool> HasAxisProperty =
            AvaloniaProperty.RegisterDirect<NumericBoxBase, bool>(nameof(HasAxis), o => o.HasAxis);

        /// <summary>編集ジェスチャ開始(スクラブ開始/編集モード入り/キー押下)。</summary>
        public static readonly RoutedEvent<RoutedEventArgs> EditStartedEvent =
            RoutedEvent.Register<NumericBoxBase, RoutedEventArgs>(nameof(EditStarted), RoutingStrategies.Bubble);

        /// <summary>編集ジェスチャ終了(スクラブ終了/確定/取消)。</summary>
        public static readonly RoutedEvent<RoutedEventArgs> EditEndedEvent =
            RoutedEvent.Register<NumericBoxBase, RoutedEventArgs>(nameof(EditEnded), RoutingStrategies.Bubble);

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

        /// <summary>
        /// 塗り(PART_Fill)を欄の外周から内側へ寄せる量(px)。枠 1px + 下地の隙間 1px。隙間に下地(暗)が
        /// 見えることで、枠と塗り(灰)の境界がはっきりする。位置もここから与える(テンプレートと二重に持たない)。
        /// </summary>
        public const double FillInset = 2.0;

        private static readonly Cursor ScrubCursor = new(StandardCursorType.SizeWestEast);
        private static readonly Cursor EditCursor = new(StandardCursorType.Ibeam);

        /// <summary>画面端の巻き戻し判定の余白(px)と、反対側へ置き直すときの端からの距離(px)。</summary>
        private const int EdgeWrapMargin = 2;
        private const int EdgeWrapInset = 4;

        /// <summary>押してからスクラブとみなすまでの横の移動量(DIP)。</summary>
        private const double ScrubThreshold = 4;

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
        private double _scrubAccum;       // 修飾キー込みの累積変位(DIP)。値 = 開始値 + 累積 × 感度
        private double _scrubLastLocalX;  // 直前ムーブの control ローカル X(DIP)。画面端で巻いたら同量ずらす

        protected NumericBoxBase()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
            Focusable = true;
            Cursor = ScrubCursor;
            // 表示モードのクリック/ドラッグは内側の TextBox より先に(トンネルで)受け取る。
            AddHandler(PointerPressedEvent, OnPreviewPointerPressed, RoutingStrategies.Tunnel);
            AddHandler(KeyDownEvent, OnPreviewKeyDown, RoutingStrategies.Tunnel);
        }

        /// <summary><c>Themes/NumericBox.axaml</c> の ControlTheme(全部の数値の型で共通)。</summary>
        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(NumericBoxBase), "NumericBox");

        public bool IsReadOnly { get => GetValue(IsReadOnlyProperty); set => SetValue(IsReadOnlyProperty, value); }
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
                    PseudoClasses.Set(":invalid", !string.IsNullOrWhiteSpace(_text) && !CanParse(_text));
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
            SyncText(IsValueUnset ? string.Empty : FormatValue());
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

        /// <summary>Up/Down・ホイール 1 押下ぶんの変化(Shift ×10・Ctrl ×0.1)。1 押下 = 1 ジェスチャ。hard range で止まる。</summary>
        public void StepBy(int direction, KeyModifiers modifiers = KeyModifiers.None)
        {
            if (IsReadOnly)
            {
                return;
            }
            bool wasEditing = _editing;
            // 動かした先の値は、開始の通知より前の状態から決める(通知のハンドラが Step などを変えても、この押下には効かない)。
            CommitStep(wasEditing ? Text : null, direction, ModifierMultiplier(modifiers),
                () => RaiseEvent(new RoutedEventArgs(EditStartedEvent)));
            if (wasEditing)
            {
                SyncText(FormatValue()); // 編集中の文字列も追従させる(確定済みなので :invalid は消える)
                PseudoClasses.Set(":invalid", false);
                _textBox?.SelectAll();
            }
            RaiseEvent(new RoutedEventArgs(EditEndedEvent));
        }

        // ===== 型ごとの部分(NumericBox<T>) =====

        /// <summary>今の値を表示の文字列にする。</summary>
        protected abstract string FormatValue();

        /// <summary>編集中の文字列が値として読めるか(:invalid の判定)。</summary>
        protected abstract bool CanParse(string text);

        /// <summary>文字列を読んで値を確定する。読めなければ何もせず false。</summary>
        protected abstract bool TryCommitText(string text);

        /// <summary>スライダの範囲での今の値の位置(0..1・クランプ済み)。範囲が無ければ false。</summary>
        protected abstract bool TryGetSliderFraction(out double fraction);

        /// <summary>スクラブを始める(今の値を開始値として覚える)。</summary>
        protected abstract void BeginScrub();

        /// <summary>
        /// スクラブの累積変位(DIP。修飾キーの倍率込み)から値を確定する。<paramref name="trackWidth"/> = スライダ表示中の
        /// 「箱の幅 = 範囲全体」の写像に使う幅。
        /// </summary>
        protected abstract void ScrubTo(double accumulatedDip, double trackWidth, KeyModifiers modifiers);

        /// <summary>
        /// 1 ステップぶん値を動かして確定する。<paramref name="editingText"/> は編集中ならその文字列(読めればそれを起点にする)。
        /// <paramref name="multiplier"/> は修飾キーの倍率。動かした先の値を決めてから <paramref name="raiseEditStarted"/> を呼び、その後で確定する。
        /// </summary>
        protected abstract void CommitStep(string? editingText, int direction, double multiplier, Action raiseEditStarted);

        /// <summary>値・書式が変わったときに、編集中でなければ表示を値から作り直し、スライダを更新する(型ごとの側から呼ぶ)。</summary>
        protected void OnValueOrFormatChanged()
        {
            if (!_editing)
            {
                UpdateText();
            }
            UpdateSlider();
        }

        /// <summary>範囲が変わったときにスライダを更新する(型ごとの側から呼ぶ)。</summary>
        protected void UpdateSlider()
        {
            double fraction = 0.0;
            bool has = IsSliderFillEnabled && TryGetSliderFraction(out fraction);
            double newFraction = has ? fraction : 0.0;
            bool hadRange = _hasSliderRange;
            double oldFraction = _sliderFraction;
            _hasSliderRange = has;
            _sliderFraction = newFraction;
            if (hadRange != has)
            {
                PseudoClasses.Set(":slider", has);
                RaisePropertyChanged(HasSliderRangeProperty, hadRange, has);
                ApplyInnerChrome();
            }
            if (oldFraction != newFraction)
            {
                RaisePropertyChanged(SliderFractionProperty, oldFraction, newFraction);
            }
            UpdateFillWidth();
        }

        /// <summary>ユーザー操作の確定の前処理(未確定の印を外す)と後処理(表示の更新)。値の代入は型ごとの側。</summary>
        protected void BeforeUserCommit() => SetCurrentValue(IsValueUnsetProperty, false);

        /// <summary><see cref="BeforeUserCommit"/> の対。編集中でなければ表示を値から作り直す。</summary>
        protected void AfterUserCommit()
        {
            if (!_editing)
            {
                UpdateText();
            }
        }

        /// <summary>修飾キーの倍率(Shift ×10・Ctrl ×0.1・両方 ×1)。スクラブ/ステップ/ホイールで共通。</summary>
        protected static double ModifierMultiplier(KeyModifiers modifiers)
        {
            double mul = 1.0;
            if (modifiers.HasFlag(KeyModifiers.Shift)) mul *= 10;
            if (modifiers.HasFlag(KeyModifiers.Control)) mul *= 0.1;
            return mul;
        }

        // ===== テンプレート・見た目 =====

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
            if (change.Property == IsValueUnsetProperty)
            {
                PseudoClasses.Set(":unset", IsValueUnset);
                if (!_editing)
                {
                    UpdateText();
                }
            }
            else if (change.Property == AxisBrushProperty)
            {
                RaisePropertyChanged(HasAxisProperty, change.OldValue != null, HasAxis);
            }
            else if (change.Property == IsSliderFillEnabledProperty)
            {
                UpdateSlider();
            }
        }

        private void UpdateText() => SyncText(IsValueUnset ? string.Empty : FormatValue());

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
            if (!commit || !TryCommitText(Text))
            {
                UpdateText(); // 取り消し・失効した入力は元に戻す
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
            if (!_scrubbing && Math.Abs(x - _pressPoint.X) > ScrubThreshold)
            {
                SetScrubbing(true);
                BeginScrub();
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
                    ScrubTo(_scrubAccum, _textBox?.Bounds.Width ?? Bounds.Width, e.KeyModifiers);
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
        /// ホイール 1 ノッチ = 1 ステップ(Shift ×10・Ctrl ×0.1)。詳細パネルのスクロールを奪わないよう、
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
    }
}
