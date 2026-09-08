using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 色編集の「ドロップダウン編集子」層(DevExpress の ColorEdit / UE の SColorBlock+OpenColorPicker 相当)。
    /// スウォッチのボタンで、クリックすると <see cref="ColorView"/> を載せたモードレスのピッカー窓を開く
    /// (開いたままシーンや他プロパティも操作できる)。
    ///
    /// 編集ジェスチャの契約(ホストが Undo/ライブ反映を組むための seam):
    ///  - 開いた時点で <see cref="ColorView.OldColor"/> = その時の <see cref="Color"/>、<see cref="EditStarted"/> 発火。
    ///  - 開いている間は操作のたびに <see cref="Color"/> が更新される(ライブ反映)。
    ///  - OK / 閉じる = 確定、キャンセル = <see cref="Color"/> を開始前へ戻してから閉じる。どちらも
    ///    <see cref="EditEnded"/>(cancelled)で通知。ホストは開始〜終了を 1 件の Undo にまとめる。
    /// </summary>
    public sealed class ColorPickerButton : Button
    {
        public static readonly StyledProperty<RgbaF> ColorProperty =
            AvaloniaProperty.Register<ColorPickerButton, RgbaF>(
                nameof(Color), RgbaF.White, defaultBindingMode: Avalonia.Data.BindingMode.TwoWay);

        /// <summary>ピッカー窓に渡す画面スポイト(null = ボタン非表示)。</summary>
        public static readonly StyledProperty<IScreenColorProvider?> ScreenColorProviderProperty =
            AvaloniaProperty.Register<ColorPickerButton, IScreenColorProvider?>(nameof(ScreenColorProvider));

        /// <summary>ピッカー窓のタイトル。</summary>
        public static readonly StyledProperty<string> PickerTitleProperty =
            AvaloniaProperty.Register<ColorPickerButton, string>(nameof(PickerTitle), "カラーピッカー");

        /// <summary>アルファ行を出すか(<see cref="ColorView.IsAlphaEnabled"/> へ渡す)。</summary>
        public static readonly StyledProperty<bool> IsAlphaEnabledProperty =
            AvaloniaProperty.Register<ColorPickerButton, bool>(nameof(IsAlphaEnabled), true);

        /// <summary>
        /// スウォッチ(このボタンとピッカー窓の Old/New)を sRGB 符号化して見せるか(既定 true)。
        /// false = 線形値をそのまま 8bit にして見せる(<see cref="ColorView.IsSrgbPreview"/> へ渡す)。
        /// </summary>
        public static readonly StyledProperty<bool> IsSrgbPreviewProperty =
            AvaloniaProperty.Register<ColorPickerButton, bool>(nameof(IsSrgbPreview), true);

        // 派生型は既定でスタイルキーが自分自身になり Button テーマが当たらない(無地のボタンになる)。
        protected override Type StyleKeyOverride => typeof(Button);

        private readonly Border _swatch;
        private readonly ColorView _picker;
        private Window? _window;
        private bool _syncing;

        /// <summary>ピッカー窓を開いた(ライブ編集の開始)。</summary>
        public event Action? EditStarted;

        /// <summary>ピッカー窓を閉じた。引数 = キャンセルされたか(その場合 <see cref="Color"/> は開始前へ戻っている)。</summary>
        public event Action<bool>? EditEnded;

        public ColorPickerButton()
        {
            ControlResources.Ensure();
            _swatch = new Border
            {
                CornerRadius = new CornerRadius(3),
                BorderThickness = new Thickness(1),
                Background = new SolidColorBrush(Color.ToSrgb()),
                VerticalAlignment = VerticalAlignment.Stretch,
                HorizontalAlignment = HorizontalAlignment.Stretch,
            };
            // 枠色はリソース参照(ホストのパレットに追従)。
            _swatch.Bind(Border.BorderBrushProperty, _swatch.GetResourceObservable("ZenControlsBorderBrush"));
            // ピッカー本体は使い回す(窓を閉じたらツリーから外し、次回また載せる)。
            _picker = new ColorView { Width = 440, Margin = new Thickness(8) };
            _picker.PropertyChanged += (_, e) =>
            {
                if (e.Property == ColorView.ColorProperty && !_syncing)
                {
                    SetCurrentValue(ColorProperty, _picker.Color);
                }
            };
            Content = _swatch;
            Padding = new Thickness(2);
            // Fluent の Button テーマは内容を中央寄せ(Center)にするため、Stretch のスウォッチが枠線だけの
            // 最小サイズに潰れる。内容揃えを Stretch にして、スウォッチが枠いっぱいに塗られるようにする。
            HorizontalContentAlignment = HorizontalAlignment.Stretch;
            VerticalContentAlignment = VerticalAlignment.Stretch;
            VerticalAlignment = VerticalAlignment.Center;
            Click += (_, _) => OpenPickerWindow();
        }

        public RgbaF Color
        {
            get => GetValue(ColorProperty);
            set => SetValue(ColorProperty, value);
        }

        public IScreenColorProvider? ScreenColorProvider
        {
            get => GetValue(ScreenColorProviderProperty);
            set => SetValue(ScreenColorProviderProperty, value);
        }

        public string PickerTitle
        {
            get => GetValue(PickerTitleProperty);
            set => SetValue(PickerTitleProperty, value);
        }

        public bool IsAlphaEnabled
        {
            get => GetValue(IsAlphaEnabledProperty);
            set => SetValue(IsAlphaEnabledProperty, value);
        }

        public bool IsSrgbPreview
        {
            get => GetValue(IsSrgbPreviewProperty);
            set => SetValue(IsSrgbPreviewProperty, value);
        }

        /// <summary>ボタンのスウォッチ表示色(<see cref="IsSrgbPreview"/> に従う)。</summary>
        private Avalonia.Media.Color SwatchDisplayColor(RgbaF c)
        {
            if (!IsAlphaEnabled)
            {
                c = new RgbaF(c.R, c.G, c.B, 1f); // RGB のみ: スウォッチは不透明で見せる
            }
            return IsSrgbPreview
                ? c.ToSrgb()
                : Avalonia.Media.Color.FromArgb(ColorMath.ToByte(c.A), ColorMath.ToByte(c.R), ColorMath.ToByte(c.G), ColorMath.ToByte(c.B));
        }

        /// <summary>ピッカー窓が開いている(ライブ編集中)か。ホストは外部変更の再読込をこれで抑止する。</summary>
        public bool IsEditing => _window != null;

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == IsSrgbPreviewProperty)
            {
                ((SolidColorBrush)_swatch.Background!).Color = SwatchDisplayColor(Color);
                _picker.IsSrgbPreview = IsSrgbPreview;
            }
            else if (change.Property == ColorProperty)
            {
                ((SolidColorBrush)_swatch.Background!).Color = SwatchDisplayColor(Color);
                // 外からの代入(外部変更の再読込・キャンセルの戻し)をピッカーへ反映。ピッカー由来の変更は
                // 同値代入になるので実質 no-op(_syncing で再帰も断つ)。
                _syncing = true;
                try { _picker.Color = Color; }
                finally { _syncing = false; }
            }
            else if (change.Property == ScreenColorProviderProperty)
            {
                _picker.ScreenColorProvider = ScreenColorProvider;
            }
            else if (change.Property == IsAlphaEnabledProperty)
            {
                _picker.IsAlphaEnabled = IsAlphaEnabled;
            }
        }

        /// <summary>ピッカー窓を開く(ボタンのクリックと同じ)。他のジェスチャ(ランプのつまみのダブルクリック等)から呼ぶ用。</summary>
        public void OpenPicker() => OpenPickerWindow();

        private void OpenPickerWindow()
        {
            if (_window != null)
            {
                _window.Activate();
                return;
            }
            // Old/New 比較(とキャンセルの戻し先)の基準は「この窓を開いた時点の色」。
            RgbaF startColor = Color;
            _picker.OldColor = startColor;

            // OK / キャンセルは同一サイズ・内容中央揃え(ラベル長が違っても揃う)で、ダイアログの慣習どおり右寄せに並べる。
            static Button DialogButton(string text) => new()
            {
                Content = text,
                Width = 84,
                Height = 26,
                Padding = new Thickness(0),
                HorizontalContentAlignment = HorizontalAlignment.Center,
                VerticalContentAlignment = VerticalAlignment.Center,
            };
            Button okButton = DialogButton("OK");
            okButton.IsDefault = true;
            Button cancelButton = DialogButton("キャンセル");
            cancelButton.IsCancel = true;
            var buttons = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 8,
                HorizontalAlignment = HorizontalAlignment.Right,
                Margin = new Thickness(8, 0, 8, 10),
            };
            buttons.Children.Add(okButton);
            buttons.Children.Add(cancelButton);
            var root = new StackPanel();
            root.Children.Add(_picker);
            root.Children.Add(buttons);

            _window = new Window
            {
                Title = PickerTitle,
                Content = root,
                SizeToContent = SizeToContent.WidthAndHeight,
                CanResize = false,
                ShowInTaskbar = false,
                WindowStartupLocation = WindowStartupLocation.CenterOwner,
            };
            bool cancelled = false;
            okButton.Click += (_, _) => _window!.Close();
            cancelButton.Click += (_, _) => { cancelled = true; _window!.Close(); };
            _window.Closed += (_, _) =>
            {
                root.Children.Remove(_picker);
                if (cancelled)
                {
                    SetCurrentValue(ColorProperty, startColor); // → ホストの Color 購読経由で元へ戻る
                }
                _window = null;
                EditEnded?.Invoke(cancelled);
            };
            EditStarted?.Invoke();
            if (TopLevel.GetTopLevel(this) is Window owner)
            {
                _window.Show(owner);
            }
            else
            {
                _window.Show();
            }
        }
    }
}
