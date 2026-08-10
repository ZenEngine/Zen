using System;
using System.Globalization;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Interactivity;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 数値入力。横ドラッグでスクラブ、クリックで直接編集(四則演算も可)。
    /// アップダウンボタンやスライダは持たない。ドラッグ中はカーソルを隠す。
    /// </summary>
    public class SpinBox : TextBox
    {
        // 派生型に既定 TextBox テーマを当てる。
        protected override Type StyleKeyOverride => typeof(TextBox);

        public static readonly StyledProperty<double> ValueProperty =
            AvaloniaProperty.Register<SpinBox, double>(nameof(Value));

        /// <summary>1px ドラッグあたりの値変化量。</summary>
        public static readonly StyledProperty<double> IncrementProperty =
            AvaloniaProperty.Register<SpinBox, double>(nameof(Increment), 0.1);

        public static readonly StyledProperty<double?> MinimumProperty =
            AvaloniaProperty.Register<SpinBox, double?>(nameof(Minimum));

        public static readonly StyledProperty<double?> MaximumProperty =
            AvaloniaProperty.Register<SpinBox, double?>(nameof(Maximum));

        public static readonly StyledProperty<string> FormatStringProperty =
            AvaloniaProperty.Register<SpinBox, string>(nameof(FormatString), "0.###");

        public double Value { get => GetValue(ValueProperty); set => SetValue(ValueProperty, value); }
        public double Increment { get => GetValue(IncrementProperty); set => SetValue(IncrementProperty, value); }
        public double? Minimum { get => GetValue(MinimumProperty); set => SetValue(MinimumProperty, value); }
        public double? Maximum { get => GetValue(MaximumProperty); set => SetValue(MaximumProperty, value); }
        public string FormatString { get => GetValue(FormatStringProperty); set => SetValue(FormatStringProperty, value); }

        /// <summary>ユーザー操作で値が変わったとき。</summary>
        public event Action<double>? ValueChanged;

        /// <summary>編集ジェスチャ開始(スクラブ開始/編集モード入り)。Undo の Batch 開始に使う。</summary>
        public event Action? EditStarted;

        /// <summary>編集ジェスチャ終了(スクラブ終了/確定)。Undo の Batch 終了に使う。</summary>
        public event Action? EditEnded;

        /// <summary>複数選択で値が割れている等、値を表示しない(ウォーターマークのみ)状態。</summary>
        public bool ValueUnset
        {
            get => _valueUnset;
            set { _valueUnset = value; UpdateText(); }
        }

        /// <summary>編集ジェスチャ中(直接編集 or スクラブ)。外部からの値更新はこの間スキップすること。</summary>
        public bool IsUserEditing => _editing || _scrubbing;

        private static readonly Cursor ScrubCursor = new(StandardCursorType.SizeWestEast);
        private static readonly Cursor HiddenCursor = new(StandardCursorType.None);
        private static readonly Cursor EditCursor = new(StandardCursorType.Ibeam);

        private bool _valueUnset;
        private bool _editing;
        private bool _pressed;
        private bool _scrubbing;
        private Point _pressPoint;
        private double _scrubAnchorLocalX;   // スクラブ基準の control ローカル X(DIP)
        private PixelPoint _scrubAnchorScreen; // その画面座標。毎ムーブここへカーソルを戻す(画面端で止めない=無制限ドラッグ)
        private PixelPoint _pressScreen;       // 押下時の画面座標(スクラブ終了時にカーソルを戻す)

        [System.Runtime.InteropServices.DllImport("user32.dll")]
        private static extern bool SetCursorPos(int x, int y);

        private static void WarpCursor(PixelPoint screen)
        {
            if (OperatingSystem.IsWindows())
            {
                _ = SetCursorPos(screen.X, screen.Y);
            }
        }

        public SpinBox()
        {
            IsReadOnly = true;          // 既定は表示モード(クリックで編集に入る)
            Cursor = ScrubCursor;       // スクラブ可能のヒント
            UpdateText();
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == ValueProperty || change.Property == FormatStringProperty)
            {
                if (!_editing)
                {
                    UpdateText();
                }
            }
        }

        private void UpdateText()
        {
            if (_editing)
            {
                return;
            }
            Text = _valueUnset ? string.Empty : Value.ToString(FormatString, CultureInfo.InvariantCulture);
        }

        private double Clamp(double v)
        {
            if (Minimum is { } min && v < min) v = min;
            if (Maximum is { } max && v > max) v = max;
            return v;
        }

        private void Commit(double v)
        {
            v = Clamp(v);
            _valueUnset = false;
            SetCurrentValue(ValueProperty, v);
            UpdateText();
            ValueChanged?.Invoke(v);
        }

        // ===== ポインタ: ドラッグ=スクラブ / クリック=編集 =====

        protected override void OnPointerPressed(PointerPressedEventArgs e)
        {
            if (_editing || !e.GetCurrentPoint(this).Properties.IsLeftButtonPressed)
            {
                base.OnPointerPressed(e);
                return;
            }
            _pressed = true;
            _scrubbing = false;
            _pressPoint = e.GetPosition(this);
            _pressScreen = this.PointToScreen(_pressPoint);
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
                _scrubbing = true;
                Cursor = HiddenCursor; // ドラッグ中はカーソル非表示
                _scrubAnchorLocalX = x;
                _scrubAnchorScreen = this.PointToScreen(local);
                EditStarted?.Invoke();
            }
            if (_scrubbing)
            {
                // アンカーからの変位を値へ反映し、カーソルをアンカーへ戻す。カーソルが画面端に達しないので
                // 無制限にドラッグでき、値もいくらでも増減できる(SetCursorPos が生む move は dx=0 で無害)。
                double dx = x - _scrubAnchorLocalX;
                if (dx != 0)
                {
                    Commit(Value + (dx * Increment));
                    WarpCursor(_scrubAnchorScreen);
                }
            }
            e.Handled = true;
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
                _scrubbing = false;
                Cursor = ScrubCursor;
                WarpCursor(_pressScreen); // 隠していたカーソルを押下位置へ戻す(飛ばない)
                EditEnded?.Invoke();
            }
            else
            {
                EnterEdit(); // 動かさずに離した=クリック=編集モード
            }
            e.Handled = true;
        }

        private void EnterEdit()
        {
            _editing = true;
            IsReadOnly = false;
            Cursor = EditCursor;
            Text = _valueUnset ? string.Empty : Value.ToString(FormatString, CultureInfo.InvariantCulture);
            EditStarted?.Invoke();
            Focus();
            SelectAll();
        }

        private void ExitEdit(bool commit)
        {
            if (!_editing)
            {
                return;
            }
            _editing = false;
            IsReadOnly = true;
            Cursor = ScrubCursor;
            if (commit && Evaluate(Text) is { } result)
            {
                Commit(result);
            }
            else
            {
                UpdateText(); // 失効した入力は元に戻す
            }
            EditEnded?.Invoke();
        }

        protected override void OnLostFocus(RoutedEventArgs e)
        {
            ExitEdit(commit: true);
            base.OnLostFocus(e);
        }

        protected override void OnKeyDown(KeyEventArgs e)
        {
            if (_editing && e.Key == Key.Enter)
            {
                ExitEdit(commit: true);
                e.Handled = true;
                return;
            }
            if (_editing && e.Key == Key.Escape)
            {
                ExitEdit(commit: false);
                e.Handled = true;
                return;
            }
            base.OnKeyDown(e);
        }

        // ===== 四則演算(+ - * / と括弧、小数)対応の簡易評価器 =====

        private static double? Evaluate(string? text)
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
