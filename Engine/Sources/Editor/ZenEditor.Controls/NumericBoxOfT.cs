using System;
using System.Numerics;
using Avalonia;
using Avalonia.Input;
using Avalonia.Interactivity;

namespace ZenEditor.Controls
{
    /// <summary><see cref="NumericBox{T}.ValueChanged"/> の引数(ユーザー操作による確定値)。</summary>
    public sealed class NumericValueChangedEventArgs<T> : RoutedEventArgs where T : struct
    {
        public NumericValueChangedEventArgs(RoutedEvent routedEvent, T oldValue, T newValue)
            : base(routedEvent)
        {
            OldValue = oldValue;
            NewValue = newValue;
        }

        public T OldValue { get; }
        public T NewValue { get; }
    }

    /// <summary>
    /// 値の型 <typeparamref name="T"/> を持つ数値入力。値・範囲・ステップを <typeparamref name="T"/> のまま扱い(double を経由しない)、
    /// 型ごとに違う解析・書式・スクラブの値の出し方・ステップだけを派生(<see cref="FloatBox"/> など)が決める。
    /// <para>
    /// 範囲は 2 段: <see cref="Minimum"/>/<see cref="Maximum"/> = hard(入力・ステップも超えられない)、
    /// <see cref="SoftMinimum"/>/<see cref="SoftMaximum"/> = soft(スクラブだけが止まる。未指定なら hard)。
    /// スクラブの 1px の変化量 = <see cref="Increment"/> × max(1, √|開始値|)(小さい値は細かく、大きい値は粗く)。
    /// スライダ表示中は「箱の幅 = 範囲全体」の写像。
    /// </para>
    /// </summary>
    public abstract class NumericBox<T> : NumericBoxBase where T : struct, INumber<T>
    {
        public static readonly StyledProperty<T> ValueProperty =
            AvaloniaProperty.Register<NumericBox<T>, T>(nameof(Value),
                defaultBindingMode: Avalonia.Data.BindingMode.TwoWay);

        /// <summary>1px ドラッグあたりの値変化量(スクラブ速度。値の大きさで √ 倍される)。</summary>
        public static readonly StyledProperty<double> IncrementProperty =
            AvaloniaProperty.Register<NumericBox<T>, double>(nameof(Increment), 0.1);

        /// <summary>Up/Down キー 1 押下の変化量(Shift で ×10、Ctrl で ×0.1)。</summary>
        public static readonly StyledProperty<T> StepProperty =
            AvaloniaProperty.Register<NumericBox<T>, T>(nameof(Step), T.One);

        public static readonly StyledProperty<T?> MinimumProperty =
            AvaloniaProperty.Register<NumericBox<T>, T?>(nameof(Minimum));

        public static readonly StyledProperty<T?> MaximumProperty =
            AvaloniaProperty.Register<NumericBox<T>, T?>(nameof(Maximum));

        /// <summary>スクラブで止まる下限(soft)。未指定なら <see cref="Minimum"/>。入力/ステップはこれを超えられる。</summary>
        public static readonly StyledProperty<T?> SoftMinimumProperty =
            AvaloniaProperty.Register<NumericBox<T>, T?>(nameof(SoftMinimum));

        /// <summary>スクラブで止まる上限(soft)。未指定なら <see cref="Maximum"/>。入力/ステップはこれを超えられる。</summary>
        public static readonly StyledProperty<T?> SoftMaximumProperty =
            AvaloniaProperty.Register<NumericBox<T>, T?>(nameof(SoftMaximum));

        /// <summary>表示の書式(<typeparamref name="T"/> の ToString の書式・不変カルチャ)。既定は型ごと。</summary>
        public static readonly StyledProperty<string> FormatStringProperty =
            AvaloniaProperty.Register<NumericBox<T>, string>(nameof(FormatString), string.Empty);

        /// <summary>ユーザー操作で値が確定したとき(スクラブ中は 1px ごと)。</summary>
        public static readonly RoutedEvent<NumericValueChangedEventArgs<T>> ValueChangedEvent =
            RoutedEvent.Register<NumericBox<T>, NumericValueChangedEventArgs<T>>(nameof(ValueChanged), RoutingStrategies.Bubble);

        public event EventHandler<NumericValueChangedEventArgs<T>>? ValueChanged
        {
            add => AddHandler(ValueChangedEvent, value);
            remove => RemoveHandler(ValueChangedEvent, value);
        }

        private T _scrubStartValue; // スクラブ開始時の値(感度の基準・累積の起点)

        public T Value { get => GetValue(ValueProperty); set => SetValue(ValueProperty, value); }
        public double Increment { get => GetValue(IncrementProperty); set => SetValue(IncrementProperty, value); }
        public T Step { get => GetValue(StepProperty); set => SetValue(StepProperty, value); }
        public T? Minimum { get => GetValue(MinimumProperty); set => SetValue(MinimumProperty, value); }
        public T? Maximum { get => GetValue(MaximumProperty); set => SetValue(MaximumProperty, value); }
        public T? SoftMinimum { get => GetValue(SoftMinimumProperty); set => SetValue(SoftMinimumProperty, value); }
        public T? SoftMaximum { get => GetValue(SoftMaximumProperty); set => SetValue(SoftMaximumProperty, value); }
        public string FormatString { get => GetValue(FormatStringProperty); set => SetValue(FormatStringProperty, value); }

        // ===== 型ごとの部分 =====

        /// <summary>文字列を値として読む(読めなければ false)。</summary>
        protected abstract bool TryParse(string text, out T value);

        /// <summary>値を表示の文字列にする(<see cref="FormatString"/> を反映する)。</summary>
        protected abstract string Format(T value);

        /// <summary>スクラブの開始値から <paramref name="offset"/>(値の単位、double)だけ動かした値。範囲の外へは型の範囲で飽和させる。</summary>
        protected abstract T Offset(T start, double offset, KeyModifiers modifiers);

        /// <summary><paramref name="basis"/> から <paramref name="direction"/> 方向へ、ステップ × <paramref name="multiplier"/> だけ動かした値。</summary>
        protected abstract T StepFrom(T basis, int direction, double multiplier);

        /// <summary>値の大きさを double にする(スクラブの √ スケールの基準。丸めてよい)。</summary>
        protected static double ToDouble(T value) => double.CreateTruncating(value);

        /// <summary>
        /// <paramref name="from"/> から <paramref name="to"/> までの差(to − from)を double で。スライダの割合と感度に使う。
        /// 両端を別々に double にすると、大きな整数で狭い範囲が 0 になる(2^53 を超える隣り合う整数など)ので、整数の型は差を正確に求めてから変換する。
        /// </summary>
        protected virtual double Distance(T from, T to) => ToDouble(to) - ToDouble(from);

        /// <summary>hard range(<see cref="Minimum"/>/<see cref="Maximum"/>)に収める。派生が確定値をさらに整える場合は上書きする。</summary>
        protected virtual T Clamp(T value)
        {
            if (Minimum is { } min && value < min) value = min;
            if (Maximum is { } max && value > max) value = max;
            return value;
        }

        /// <summary>スクラブ用の範囲: soft range(未指定なら hard range)に収める。</summary>
        protected T ClampSoft(T value)
        {
            if ((SoftMinimum ?? Minimum) is { } min && value < min) value = min;
            if ((SoftMaximum ?? Maximum) is { } max && value > max) value = max;
            return value;
        }

        /// <summary>ユーザー操作の確定値を反映し <see cref="ValueChanged"/> を発火する(hard range に収める)。</summary>
        protected void Commit(T value)
        {
            value = Clamp(value);
            T old = Value;
            BeforeUserCommit();
            SetCurrentValue(ValueProperty, value);
            AfterUserCommit();
            RaiseEvent(new NumericValueChangedEventArgs<T>(ValueChangedEvent, old, value));
        }

        // ===== NumericBoxBase の実装 =====

        protected sealed override string FormatValue() => Format(Value);

        protected sealed override bool CanParse(string text) => TryParse(text, out _);

        protected sealed override bool TryCommitText(string text)
        {
            if (!TryParse(text, out T value))
            {
                return false;
            }
            Commit(value);
            return true;
        }

        /// <summary>スライダの範囲: soft が両方あればそれ、無ければ hard が両方あればそれ。</summary>
        private bool TryGetSliderRange(out T min, out T max)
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
            (min, max) = (T.Zero, T.Zero);
            return false;
        }

        protected sealed override bool TryGetSliderFraction(out double fraction)
        {
            if (!TryGetSliderRange(out T min, out T max))
            {
                fraction = 0.0;
                return false;
            }
            double span = Distance(min, max);
            fraction = span > 0.0 ? Math.Clamp(Distance(min, Value) / span, 0.0, 1.0) : 0.0;
            return true;
        }

        protected sealed override void BeginScrub() => _scrubStartValue = Value;

        protected sealed override void ScrubTo(double accumulatedDip, double trackWidth, KeyModifiers modifiers)
        {
            double sensitivity;
            if (HasSliderRange && TryGetSliderRange(out T min, out T max))
            {
                // スライダ表示中: 箱の幅 = 範囲全体(√スケール無し)。UE の SSpinBox と同じ写像。
                sensitivity = Distance(min, max) / Math.Max(1.0, trackWidth);
            }
            else
            {
                sensitivity = Increment * Math.Max(1.0, Math.Sqrt(Math.Abs(ToDouble(_scrubStartValue))));
            }
            Commit(ClampSoft(Offset(_scrubStartValue, accumulatedDip * sensitivity, modifiers)));
        }

        protected sealed override void CommitStep(string? editingText, int direction, double multiplier, Action raiseEditStarted)
        {
            T basis = editingText != null && TryParse(editingText, out T typed) ? typed : Value;
            T target = StepFrom(basis, direction, multiplier);
            raiseEditStarted();
            Commit(target);
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == ValueProperty || change.Property == FormatStringProperty)
            {
                OnValueOrFormatChanged();
            }
            else if (change.Property == MinimumProperty || change.Property == MaximumProperty
                || change.Property == SoftMinimumProperty || change.Property == SoftMaximumProperty)
            {
                UpdateSlider();
            }
        }
    }
}
