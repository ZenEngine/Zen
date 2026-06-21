using System.ComponentModel;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Markup.Xaml;
using ZenEditor.Mathematics;

namespace ZenEditor.UI.Controls
{
    /// <summary>
    /// 円形 HSV をメインに、RGBA(線形 0-1)/ HSV / Hex(sRGB)を連動表示・編集する ColorPicker。
    /// 画面スポイト付き(Windows)。公開値は <see cref="Color"/>(<see cref="LinearColor"/>)。
    /// </summary>
    public partial class ColorPicker : UserControl
    {
        /// <summary>選択中の色(線形 RGBA 0-1)。双方向バインド可能。</summary>
        public static readonly StyledProperty<LinearColor> ColorProperty =
            AvaloniaProperty.Register<ColorPicker, LinearColor>(
                nameof(Color), LinearColor.White, defaultBindingMode: Avalonia.Data.BindingMode.TwoWay);

        private readonly ColorPickerViewModel _vm = new();
        private bool _syncing;

        public ColorPicker()
        {
            InitializeComponent();
            DataContext = _vm;
            _vm.PropertyChanged += OnViewModelChanged;
            this.FindControl<Button>("EyedropperButton")!.Click += async (_, _) => await PickFromScreenAsync();

            // 初期値を VM へ反映。
            _vm.SetLinear(Color.R, Color.G, Color.B, Color.A);
        }

        public LinearColor Color
        {
            get => GetValue(ColorProperty);
            set => SetValue(ColorProperty, value);
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            // 外部から Color が変わったら VM へ流す。
            if (change.Property == ColorProperty && !_syncing)
            {
                LinearColor c = Color;
                _vm.SetLinear(c.R, c.G, c.B, c.A);
            }
        }

        private void OnViewModelChanged(object? sender, PropertyChangedEventArgs e)
        {
            // VM の真値が変わったら公開 Color へ反映(再入防止)。
            if (e.PropertyName == nameof(ColorPickerViewModel.Color))
            {
                _syncing = true;
                Color = _vm.Color;
                _syncing = false;
            }
        }

        private async System.Threading.Tasks.Task PickFromScreenAsync()
        {
            (byte R, byte G, byte B)? picked = await ScreenColorPicker.PickAsync();
            if (picked is { } c)
            {
                _vm.SetLinear(
                    ColorMath.SrgbToLinear(c.R / 255f),
                    ColorMath.SrgbToLinear(c.G / 255f),
                    ColorMath.SrgbToLinear(c.B / 255f),
                    _vm.A);
            }
        }

        private void InitializeComponent() => AvaloniaXamlLoader.Load(this);
    }
}
