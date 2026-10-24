using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Data;
using Avalonia.Interactivity;
using Avalonia.Styling;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 多ストップ・カラーグラデーションの複合編集子。上段 = <see cref="ColorGradientRamp"/>(帯 + つまみ)、
    /// 下段 = 選択ストップの位置 / 色(<see cref="ColorPickerButton"/>) / 不透明度 / 削除 と補間方式。
    /// 値の真実は <see cref="Gradient"/>(<see cref="ColorGradient"/>)。編集子はそれを直接書き、ホストは
    /// <see cref="ColorGradient.Changed"/> と <see cref="EditStarted"/>/<see cref="EditEnded"/> で Undo/ライブ反映を組む。
    /// 擬似クラス: <c>:empty</c> = 選択なし、<c>:color</c>/<c>:alpha</c> = 選択ストップの軌道。
    /// </summary>
    public class ColorGradientEditor : TemplatedControl
    {
        public static readonly StyledProperty<ColorGradient?> GradientProperty =
            AvaloniaProperty.Register<ColorGradientEditor, ColorGradient?>(nameof(Gradient));

        public static readonly StyledProperty<GradientStopRef?> SelectedStopProperty =
            AvaloniaProperty.Register<ColorGradientEditor, GradientStopRef?>(
                nameof(SelectedStop), defaultBindingMode: BindingMode.TwoWay);

        public static readonly StyledProperty<bool> ShowAlphaProperty =
            AvaloniaProperty.Register<ColorGradientEditor, bool>(nameof(ShowAlpha), true);

        public static readonly StyledProperty<bool> IsSrgbPreviewProperty =
            AvaloniaProperty.Register<ColorGradientEditor, bool>(nameof(IsSrgbPreview), true);

        /// <summary>色ピッカーに渡す画面スポイト(null = ボタン非表示)。</summary>
        public static readonly StyledProperty<IScreenColorProvider?> ScreenColorProviderProperty =
            AvaloniaProperty.Register<ColorGradientEditor, IScreenColorProvider?>(nameof(ScreenColorProvider));

        /// <summary>選択ストップの位置(テンプレート結線用。0..1)。</summary>
        internal static readonly StyledProperty<double> StopPositionProperty =
            AvaloniaProperty.Register<ColorGradientEditor, double>(nameof(StopPosition), defaultBindingMode: BindingMode.TwoWay);

        /// <summary>選択色ストップの色(テンプレート結線用)。</summary>
        internal static readonly StyledProperty<RgbaF> StopColorProperty =
            AvaloniaProperty.Register<ColorGradientEditor, RgbaF>(nameof(StopColor), RgbaF.White, defaultBindingMode: BindingMode.TwoWay);

        /// <summary>選択不透明度ストップの値(テンプレート結線用。0..1)。</summary>
        internal static readonly StyledProperty<double> StopAlphaProperty =
            AvaloniaProperty.Register<ColorGradientEditor, double>(nameof(StopAlpha), 1.0, defaultBindingMode: BindingMode.TwoWay);

        /// <summary>補間方式のコンボ添字(0 = Linear, 1 = Constant。テンプレート結線用)。</summary>
        internal static readonly StyledProperty<int> InterpolationIndexProperty =
            AvaloniaProperty.Register<ColorGradientEditor, int>(nameof(InterpolationIndex), defaultBindingMode: BindingMode.TwoWay);

        /// <summary>選択ストップを削除できるか(選択あり・その軌道に 2 本以上)。</summary>
        internal static readonly StyledProperty<bool> CanDeleteStopProperty =
            AvaloniaProperty.Register<ColorGradientEditor, bool>(nameof(CanDeleteStop));

        private ColorGradientRamp? _ramp;
        private ColorPickerButton? _colorButton;
        private Button? _deleteButton;
        private bool _syncing;

        public ColorGradientEditor()
        {
            ControlResources.Ensure();
            SetCurrentValue(ThemeProperty, DefaultTheme);
            UpdatePseudoClasses();
        }

        /// <summary><c>Themes/ColorGradientEditor.axaml</c> の ControlTheme(遅延ロード・共有)。</summary>
        public static ControlTheme DefaultTheme => ControlResources.LoadTheme(typeof(ColorGradientEditor), nameof(ColorGradientEditor));

        /// <summary>編集ジェスチャの開始(ランプのドラッグ/追加/削除、色ピッカー窓、数値欄)。</summary>
        public event Action? EditStarted;

        /// <summary>編集ジェスチャの終了。</summary>
        public event Action? EditEnded;

        public ColorGradient? Gradient { get => GetValue(GradientProperty); set => SetValue(GradientProperty, value); }
        public GradientStopRef? SelectedStop { get => GetValue(SelectedStopProperty); set => SetValue(SelectedStopProperty, value); }
        public bool ShowAlpha { get => GetValue(ShowAlphaProperty); set => SetValue(ShowAlphaProperty, value); }
        public bool IsSrgbPreview { get => GetValue(IsSrgbPreviewProperty); set => SetValue(IsSrgbPreviewProperty, value); }
        public IScreenColorProvider? ScreenColorProvider { get => GetValue(ScreenColorProviderProperty); set => SetValue(ScreenColorProviderProperty, value); }

        internal double StopPosition { get => GetValue(StopPositionProperty); set => SetValue(StopPositionProperty, value); }
        internal RgbaF StopColor { get => GetValue(StopColorProperty); set => SetValue(StopColorProperty, value); }
        internal double StopAlpha { get => GetValue(StopAlphaProperty); set => SetValue(StopAlphaProperty, value); }
        internal int InterpolationIndex { get => GetValue(InterpolationIndexProperty); set => SetValue(InterpolationIndexProperty, value); }
        internal bool CanDeleteStop { get => GetValue(CanDeleteStopProperty); private set => SetValue(CanDeleteStopProperty, value); }

        /// <summary>内部のランプ(テスト/ホストのコンテキストメニュー結線用)。</summary>
        public ColorGradientRamp? Ramp => _ramp;

        protected override void OnApplyTemplate(TemplateAppliedEventArgs e)
        {
            base.OnApplyTemplate(e);
            if (_ramp != null)
            {
                _ramp.EditStarted -= OnPartEditStarted;
                _ramp.EditEnded -= OnPartEditEnded;
                _ramp.StopActivated -= OnStopActivated;
            }
            if (_colorButton != null)
            {
                _colorButton.EditStarted -= OnPartEditStarted;
                _colorButton.EditEnded -= OnColorEditEnded;
            }
            if (_deleteButton != null)
            {
                _deleteButton.Click -= OnDeleteClick;
            }

            _ramp = e.NameScope.Find<ColorGradientRamp>("PART_Ramp");
            _colorButton = e.NameScope.Find<ColorPickerButton>("PART_Color");
            _deleteButton = e.NameScope.Find<Button>("PART_Delete");

            if (_ramp != null)
            {
                _ramp.EditStarted += OnPartEditStarted;
                _ramp.EditEnded += OnPartEditEnded;
                _ramp.StopActivated += OnStopActivated;
            }
            if (_colorButton != null)
            {
                _colorButton.EditStarted += OnPartEditStarted;
                _colorButton.EditEnded += OnColorEditEnded;
            }
            if (_deleteButton != null)
            {
                _deleteButton.Click += OnDeleteClick;
            }
            foreach (string name in new[] { "PART_Position", "PART_Alpha" })
            {
                if (e.NameScope.Find<NumericBox>(name) is { } box)
                {
                    box.EditStarted += (_, _) => OnPartEditStarted();
                    box.EditEnded += (_, _) => OnPartEditEnded();
                }
            }
            SyncFromModel();
        }

        private void OnPartEditStarted() => EditStarted?.Invoke();
        private void OnPartEditEnded() => EditEnded?.Invoke();
        private void OnColorEditEnded(bool _) => EditEnded?.Invoke();

        private void OnStopActivated(GradientStopRef stop)
        {
            if (stop.Track == GradientTrack.Color)
            {
                _colorButton?.OpenPicker();
            }
        }

        private void OnDeleteClick(object? sender, RoutedEventArgs e)
        {
            if (SelectedStop is { } sel)
            {
                _ramp?.DeleteStop(sel);
            }
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == GradientProperty)
            {
                if (change.OldValue is ColorGradient old)
                {
                    old.Changed -= OnGradientChanged;
                }
                if (change.NewValue is ColorGradient now)
                {
                    now.Changed += OnGradientChanged;
                }
                SetCurrentValue(SelectedStopProperty, null);
                SyncFromModel();
            }
            else if (change.Property == SelectedStopProperty)
            {
                UpdatePseudoClasses();
                SyncFromModel();
            }
            else if (_syncing || Gradient is not { } g)
            {
                return;
            }
            else if (change.Property == StopPositionProperty && SelectedStop is { } s1)
            {
                g.MoveStop(s1, (float)StopPosition);
            }
            else if (change.Property == StopColorProperty && SelectedStop is { Track: GradientTrack.Color } s2)
            {
                g.SetColor(s2.Id, StopColor);
            }
            else if (change.Property == StopAlphaProperty && SelectedStop is { Track: GradientTrack.Alpha } s3)
            {
                g.SetAlpha(s3.Id, (float)StopAlpha);
            }
            else if (change.Property == InterpolationIndexProperty)
            {
                GradientInterpolation mode = InterpolationIndex == 1 ? GradientInterpolation.Constant : GradientInterpolation.Linear;
                if (g.Interpolation != mode)
                {
                    EditStarted?.Invoke();
                    g.Interpolation = mode;
                    EditEnded?.Invoke();
                }
            }
        }

        private void OnGradientChanged(GradientStopRef? _) => SyncFromModel();

        /// <summary>モデル → 下段の欄(位置/色/不透明度/補間/削除可否)。</summary>
        private void SyncFromModel()
        {
            if (_syncing)
            {
                return;
            }
            _syncing = true;
            try
            {
                ColorGradient? g = Gradient;
                GradientStopRef? sel = SelectedStop;
                if (g == null || sel is not { } s || g.PositionOf(s) is not { } pos)
                {
                    CanDeleteStop = false;
                    SetCurrentValue(InterpolationIndexProperty, g?.Interpolation == GradientInterpolation.Constant ? 1 : 0);
                    return;
                }
                SetCurrentValue(StopPositionProperty, pos);
                if (s.Track == GradientTrack.Color && g.TryGetColorStop(s.Id, out ColorGradientStop cs))
                {
                    SetCurrentValue(StopColorProperty, cs.Color);
                }
                else if (s.Track == GradientTrack.Alpha && g.TryGetAlphaStop(s.Id, out AlphaGradientStop @as))
                {
                    SetCurrentValue(StopAlphaProperty, @as.Alpha);
                }
                SetCurrentValue(InterpolationIndexProperty, g.Interpolation == GradientInterpolation.Constant ? 1 : 0);
                CanDeleteStop = g.StopCount(s.Track) > 1;
            }
            finally
            {
                _syncing = false;
            }
        }

        private void UpdatePseudoClasses()
        {
            GradientStopRef? sel = SelectedStop;
            PseudoClasses.Set(":empty", sel == null);
            PseudoClasses.Set(":color", sel is { Track: GradientTrack.Color });
            PseudoClasses.Set(":alpha", sel is { Track: GradientTrack.Alpha });
        }
    }
}
