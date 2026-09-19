using System;
using System.Collections.Generic;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Metadata;
using Avalonia.Controls.Primitives;
using Avalonia.Interactivity;

namespace ZenEditor.Controls
{
    /// <summary><see cref="VectorBox.ComponentChanged"/> の引数(どの成分がユーザー操作で変わったか)。</summary>
    public sealed class VectorComponentChangedEventArgs : RoutedEventArgs
    {
        public VectorComponentChangedEventArgs(RoutedEvent routedEvent, int index, double oldValue, double newValue)
            : base(routedEvent)
        {
            Index = index;
            OldValue = oldValue;
            NewValue = newValue;
        }

        /// <summary>成分の添字(0=X, 1=Y, 2=Z, 3=W)。</summary>
        public int Index { get; }
        public double OldValue { get; }
        public double NewValue { get; }
    }

    /// <summary><see cref="VectorBox.EditStarted"/>/<see cref="VectorBox.EditEnded"/> の引数(どの成分のジェスチャか)。</summary>
    public sealed class VectorEditEventArgs : RoutedEventArgs
    {
        public VectorEditEventArgs(RoutedEvent routedEvent, int index) : base(routedEvent) => Index = index;

        /// <summary>成分の添字(0=X, 1=Y, 2=Z, 3=W)。</summary>
        public int Index { get; }
    }

    /// <summary>
    /// N 成分(2..4)の数値ベクトル編集(lookless)。成分ごとに <see cref="NumericBox"/> を横に並べ、
    /// 各成分の左端に軸色ストライプ(<c>ZenControlsAxisX/Y/Z/WBrush</c>)を出す。
    /// <para>
    /// 値は <see cref="X"/>/<see cref="Y"/>/<see cref="Z"/>/<see cref="W"/>。ユーザー操作は
    /// <see cref="ComponentChanged"/>(添字付き)で通知し、プログラムからの代入はエコーしない。
    /// 編集ジェスチャは成分の <see cref="NumericBox.EditStarted"/>/<see cref="NumericBox.EditEnded"/> をそのまま転送する。
    /// </para>
    /// <para>
    /// テンプレート部品: <c>PART_Panel</c>(Panel)。成分数が動的なので、NumericBox 自体はテンプレートに書かず
    /// コントロールが <see cref="Dimension"/> に従って PART_Panel へ生成する(テンプレートは並べ方だけを決める)。
    /// </para>
    /// </summary>
    [TemplatePart(PartPanel, typeof(Panel))]
    public class VectorBox : TemplatedControl
    {
        public const string PartPanel = "PART_Panel";

        private static readonly string[] DefaultLabels = { "X", "Y", "Z", "W" };
        private static readonly string[] AxisBrushKeys =
            { "ZenControlsAxisXBrush", "ZenControlsAxisYBrush", "ZenControlsAxisZBrush", "ZenControlsAxisWBrush" };

        /// <summary>成分数(2..4)。</summary>
        public static readonly StyledProperty<int> DimensionProperty =
            AvaloniaProperty.Register<VectorBox, int>(nameof(Dimension), 3, coerce: (_, v) => Math.Clamp(v, 2, 4));

        /// <summary>成分ラベル(ツールチップ)。null なら X/Y/Z/W。</summary>
        public static readonly StyledProperty<IReadOnlyList<string>?> LabelsProperty =
            AvaloniaProperty.Register<VectorBox, IReadOnlyList<string>?>(nameof(Labels));

        public static readonly StyledProperty<double> XProperty =
            AvaloniaProperty.Register<VectorBox, double>(nameof(X), defaultBindingMode: Avalonia.Data.BindingMode.TwoWay);
        public static readonly StyledProperty<double> YProperty =
            AvaloniaProperty.Register<VectorBox, double>(nameof(Y), defaultBindingMode: Avalonia.Data.BindingMode.TwoWay);
        public static readonly StyledProperty<double> ZProperty =
            AvaloniaProperty.Register<VectorBox, double>(nameof(Z), defaultBindingMode: Avalonia.Data.BindingMode.TwoWay);
        public static readonly StyledProperty<double> WProperty =
            AvaloniaProperty.Register<VectorBox, double>(nameof(W), defaultBindingMode: Avalonia.Data.BindingMode.TwoWay);

        /// <summary>成分ごとの「値未確定」(bit i = 成分 i)。複数選択で割れている成分だけプレースホルダにする。</summary>
        public static readonly StyledProperty<int> UnsetMaskProperty =
            AvaloniaProperty.Register<VectorBox, int>(nameof(UnsetMask));

        public static readonly StyledProperty<double> IncrementProperty =
            AvaloniaProperty.Register<VectorBox, double>(nameof(Increment), 0.05);
        public static readonly StyledProperty<double> StepProperty =
            AvaloniaProperty.Register<VectorBox, double>(nameof(Step), 0.1);
        public static readonly StyledProperty<string> FormatStringProperty =
            AvaloniaProperty.Register<VectorBox, string>(nameof(FormatString), NumericBox.DefaultFormat);
        /// <summary>読み取り専用(全成分へ転送。<see cref="NumericBox.IsReadOnly"/> 参照)。</summary>
        public static readonly StyledProperty<bool> IsReadOnlyProperty =
            AvaloniaProperty.Register<VectorBox, bool>(nameof(IsReadOnly));
        public static readonly StyledProperty<bool> IsIntegerProperty =
            AvaloniaProperty.Register<VectorBox, bool>(nameof(IsInteger));
        public static readonly StyledProperty<double?> MinimumProperty =
            AvaloniaProperty.Register<VectorBox, double?>(nameof(Minimum));
        public static readonly StyledProperty<double?> MaximumProperty =
            AvaloniaProperty.Register<VectorBox, double?>(nameof(Maximum));
        /// <summary>スクラブで止まる範囲(soft)。各成分の NumericBox へ転送。未指定なら hard range。</summary>
        public static readonly StyledProperty<double?> SoftMinimumProperty =
            AvaloniaProperty.Register<VectorBox, double?>(nameof(SoftMinimum));
        public static readonly StyledProperty<double?> SoftMaximumProperty =
            AvaloniaProperty.Register<VectorBox, double?>(nameof(SoftMaximum));
        public static readonly StyledProperty<string?> PlaceholderTextProperty =
            AvaloniaProperty.Register<VectorBox, string?>(nameof(PlaceholderText), "—");
        /// <summary>成分 1 個の最小幅。</summary>
        public static readonly StyledProperty<double> ComponentWidthProperty =
            AvaloniaProperty.Register<VectorBox, double>(nameof(ComponentWidth), 56);

        public static readonly DirectProperty<VectorBox, bool> IsEditingProperty =
            AvaloniaProperty.RegisterDirect<VectorBox, bool>(nameof(IsEditing), o => o.IsEditing);

        public static readonly RoutedEvent<VectorComponentChangedEventArgs> ComponentChangedEvent =
            RoutedEvent.Register<VectorBox, VectorComponentChangedEventArgs>(nameof(ComponentChanged), RoutingStrategies.Bubble);
        public static readonly RoutedEvent<VectorEditEventArgs> EditStartedEvent =
            RoutedEvent.Register<VectorBox, VectorEditEventArgs>(nameof(EditStarted), RoutingStrategies.Bubble);
        public static readonly RoutedEvent<VectorEditEventArgs> EditEndedEvent =
            RoutedEvent.Register<VectorBox, VectorEditEventArgs>(nameof(EditEnded), RoutingStrategies.Bubble);

        public event EventHandler<VectorComponentChangedEventArgs>? ComponentChanged
        {
            add => AddHandler(ComponentChangedEvent, value);
            remove => RemoveHandler(ComponentChangedEvent, value);
        }

        public event EventHandler<VectorEditEventArgs>? EditStarted
        {
            add => AddHandler(EditStartedEvent, value);
            remove => RemoveHandler(EditStartedEvent, value);
        }

        public event EventHandler<VectorEditEventArgs>? EditEnded
        {
            add => AddHandler(EditEndedEvent, value);
            remove => RemoveHandler(EditEndedEvent, value);
        }

        private static readonly StyledProperty<double>[] ComponentProperties = { XProperty, YProperty, ZProperty, WProperty };

        private Panel? _panel;
        private readonly List<NumericBox> _boxes = new();
        private bool _syncing;
        private int _editingCount;

        public VectorBox()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
        }

        /// <summary><c>Themes/VectorBox.axaml</c> の ControlTheme。</summary>
        public static Avalonia.Styling.ControlTheme DefaultTheme =>
            ControlResources.LoadTheme(typeof(VectorBox), nameof(VectorBox));

        public int Dimension { get => GetValue(DimensionProperty); set => SetValue(DimensionProperty, value); }
        public IReadOnlyList<string>? Labels { get => GetValue(LabelsProperty); set => SetValue(LabelsProperty, value); }
        public double X { get => GetValue(XProperty); set => SetValue(XProperty, value); }
        public double Y { get => GetValue(YProperty); set => SetValue(YProperty, value); }
        public double Z { get => GetValue(ZProperty); set => SetValue(ZProperty, value); }
        public double W { get => GetValue(WProperty); set => SetValue(WProperty, value); }
        public int UnsetMask { get => GetValue(UnsetMaskProperty); set => SetValue(UnsetMaskProperty, value); }
        public double Increment { get => GetValue(IncrementProperty); set => SetValue(IncrementProperty, value); }
        public double Step { get => GetValue(StepProperty); set => SetValue(StepProperty, value); }
        public string FormatString { get => GetValue(FormatStringProperty); set => SetValue(FormatStringProperty, value); }
        public bool IsInteger { get => GetValue(IsIntegerProperty); set => SetValue(IsIntegerProperty, value); }
        public bool IsReadOnly { get => GetValue(IsReadOnlyProperty); set => SetValue(IsReadOnlyProperty, value); }
        public double? Minimum { get => GetValue(MinimumProperty); set => SetValue(MinimumProperty, value); }
        public double? Maximum { get => GetValue(MaximumProperty); set => SetValue(MaximumProperty, value); }
        public double? SoftMinimum { get => GetValue(SoftMinimumProperty); set => SetValue(SoftMinimumProperty, value); }
        public double? SoftMaximum { get => GetValue(SoftMaximumProperty); set => SetValue(SoftMaximumProperty, value); }
        public string? PlaceholderText { get => GetValue(PlaceholderTextProperty); set => SetValue(PlaceholderTextProperty, value); }
        public double ComponentWidth { get => GetValue(ComponentWidthProperty); set => SetValue(ComponentWidthProperty, value); }

        /// <summary>いずれかの成分が編集ジェスチャ中。外部からの値更新はこの間スキップすること。</summary>
        public bool IsEditing => _editingCount > 0;

        /// <summary>成分 index の値(0=X … 3=W)。</summary>
        public double GetComponent(int index) => GetValue(ComponentProperties[index]);

        /// <summary>成分 index の値を設定する(プログラム更新。<see cref="ComponentChanged"/> は発火しない)。</summary>
        public void SetComponent(int index, double value) => SetValue(ComponentProperties[index], value);

        /// <summary>生成済みの成分ボックス(テンプレート適用後)。テストと細かな調整用。</summary>
        public IReadOnlyList<NumericBox> Components => _boxes;

        protected override void OnApplyTemplate(TemplateAppliedEventArgs e)
        {
            base.OnApplyTemplate(e);
            _panel = e.NameScope.Find<Panel>(PartPanel);
            RebuildBoxes();
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == DimensionProperty || change.Property == LabelsProperty)
            {
                RebuildBoxes();
                return;
            }
            if (_syncing)
            {
                return;
            }
            int idx = Array.IndexOf(ComponentProperties, change.Property);
            if (idx >= 0)
            {
                if (idx < _boxes.Count && !_boxes[idx].IsUserEditing)
                {
                    _boxes[idx].Value = GetComponent(idx);
                }
                return;
            }
            if (change.Property == UnsetMaskProperty)
            {
                for (int i = 0; i < _boxes.Count; i++)
                {
                    _boxes[i].IsValueUnset = (UnsetMask & (1 << i)) != 0;
                }
            }
            else if (change.Property == IncrementProperty || change.Property == StepProperty
                || change.Property == FormatStringProperty || change.Property == IsIntegerProperty
                || change.Property == IsReadOnlyProperty
                || change.Property == MinimumProperty || change.Property == MaximumProperty
                || change.Property == SoftMinimumProperty || change.Property == SoftMaximumProperty
                || change.Property == PlaceholderTextProperty || change.Property == ComponentWidthProperty)
            {
                foreach (NumericBox box in _boxes)
                {
                    ApplyShared(box);
                }
            }
        }

        private void ApplyShared(NumericBox box)
        {
            box.Increment = Increment;
            box.Step = Step;
            box.FormatString = FormatString;
            box.IsInteger = IsInteger;
            box.IsReadOnly = IsReadOnly;
            box.Minimum = Minimum;
            box.Maximum = Maximum;
            box.SoftMinimum = SoftMinimum;
            box.SoftMaximum = SoftMaximum;
            box.PlaceholderText = PlaceholderText;
            box.MinWidth = ComponentWidth;
        }

        private void RebuildBoxes()
        {
            if (_panel == null)
            {
                return;
            }
            _panel.Children.Clear();
            _boxes.Clear();
            int n = Dimension;
            IReadOnlyList<string>? labels = Labels;
            for (int i = 0; i < n; i++)
            {
                int index = i;
                var box = new NumericBox
                {
                    Value = GetComponent(i),
                    IsValueUnset = (UnsetMask & (1 << i)) != 0,
                    Margin = new Thickness(i == 0 ? 0 : 4, 0, 0, 0), // 等幅セル間の隙間(UniformGrid は Spacing を持たない)
                };
                ApplyShared(box);
                // 軸色はリソース参照(ホストのパレットに追従)。
                box.Bind(NumericBox.AxisBrushProperty, box.GetResourceObservable(AxisBrushKeys[i]));
                string label = labels != null && i < labels.Count ? labels[i] : DefaultLabels[i];
                ToolTip.SetTip(box, label);
                box.ValueChanged += (_, e) =>
                {
                    _syncing = true;
                    try
                    {
                        SetCurrentValue(ComponentProperties[index], e.NewValue);
                    }
                    finally
                    {
                        _syncing = false;
                    }
                    RaiseEvent(new VectorComponentChangedEventArgs(ComponentChangedEvent, index, e.OldValue, e.NewValue));
                    e.Handled = true; // 成分の ValueChanged を外へ漏らさない(親は ComponentChanged を見る)
                };
                box.EditStarted += (_, e) =>
                {
                    bool was = IsEditing;
                    _editingCount++;
                    if (!was)
                    {
                        RaisePropertyChanged(IsEditingProperty, false, true);
                    }
                    RaiseEvent(new VectorEditEventArgs(EditStartedEvent, index));
                    e.Handled = true;
                };
                box.EditEnded += (_, e) =>
                {
                    _editingCount = Math.Max(0, _editingCount - 1);
                    if (!IsEditing)
                    {
                        RaisePropertyChanged(IsEditingProperty, true, false);
                    }
                    RaiseEvent(new VectorEditEventArgs(EditEndedEvent, index));
                    e.Handled = true;
                };
                _boxes.Add(box);
                _panel.Children.Add(box);
            }
        }
    }
}
