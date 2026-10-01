using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Platform;
using ZenEditor.App.ViewModels;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>
    /// テクスチャビューアの View。表示状態とピクセル変換は <see cref="TextureViewerViewModel"/> が持ち、
    /// ここはその Display をビットマップ化して描く。ツールバーとバインディングは axaml 側。
    /// ズーム(ホイール・カーソル基準)/パン(ドラッグ)は View の実装詳細として code-behind に持つ。
    /// </summary>
    public partial class TextureViewer : UserControl
    {
        // 再利用可能コントロールとしての公開契約は StyledProperty(バインド可・XAML 設定可)。
        // 呼び出し側は Model へ手動購読せず、Binding(Source=asset)でここへ繋ぐ。
        // 値は OnPropertyChanged で VM へ転送する(プレゼンテーションロジックは VM が持つ)。

        /// <summary>mip プレビューの有無(false = ドロップダウングレーアウト)。</summary>
        public static readonly StyledProperty<bool> HasMipsProperty =
            AvaloniaProperty.Register<TextureViewer, bool>(nameof(HasMips), defaultValue: true);

        public bool HasMips
        {
            get => GetValue(HasMipsProperty);
            set => SetValue(HasMipsProperty, value);
        }

        /// <summary>アセットの Address Mode(タイリング検査の繰り返し規則=サンプラ準拠)。</summary>
        public static readonly StyledProperty<ZenEditor.Core.Assets.TextureAddress> AddressModeProperty =
            AvaloniaProperty.Register<TextureViewer, ZenEditor.Core.Assets.TextureAddress>(nameof(AddressMode));

        public ZenEditor.Core.Assets.TextureAddress AddressMode
        {
            get => GetValue(AddressModeProperty);
            set => SetValue(AddressModeProperty, value);
        }

        /// <summary>アセットの Flip Green Channel(表示も cook と同じく G を反転する)。</summary>
        public static readonly StyledProperty<bool> FlipGreenChannelProperty =
            AvaloniaProperty.Register<TextureViewer, bool>(nameof(FlipGreenChannel));

        public bool FlipGreenChannel
        {
            get => GetValue(FlipGreenChannelProperty);
            set => SetValue(FlipGreenChannelProperty, value);
        }

        /// <summary>
        /// 表示する画像(null = 画像なし)。「どの画像を表示しているか」は状態なのでプロパティで持つ
        /// (Image.Source と同形)。差し替え時のビューフィットは Source 変更に対するこのコントロールの
        /// 振る舞い(表示ポリシー)としてここで行う。
        /// </summary>
        public static readonly StyledProperty<TexturePixelSource?> SourceProperty =
            AvaloniaProperty.Register<TextureViewer, TexturePixelSource?>(nameof(Source));

        public TexturePixelSource? Source
        {
            get => GetValue(SourceProperty);
            set => SetValue(SourceProperty, value);
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == HasMipsProperty)
            {
                ViewModel.SetHasMips(change.GetNewValue<bool>());
            }
            else if (change.Property == AddressModeProperty)
            {
                ViewModel.AddressMode = change.GetNewValue<ZenEditor.Core.Assets.TextureAddress>();
            }
            else if (change.Property == FlipGreenChannelProperty)
            {
                ViewModel.FlipGreenChannel = change.GetNewValue<bool>();
            }
            else if (change.Property == SourceProperty)
            {
                ViewModel.SetSource(change.GetNewValue<TexturePixelSource?>(), HasMips);
                if (Viewport.Bounds is { Width: > 0, Height: > 0 })
                {
                    FitToView();
                }
                else
                {
                    _pendingFit = true; // レイアウト確定後に LayoutUpdated でフィット
                }
            }
        }

        private readonly ScaleTransform _scale = new(1, 1);
        private readonly TranslateTransform _translate = new(0, 0);

        private bool _pendingFit;
        private bool _panning;
        private Point _panOrigin;
        private double _panStartX;
        private double _panStartY;

        public TextureViewerViewModel ViewModel { get; }

        public TextureViewer()
        {
            InitializeComponent();
            ViewModel = new TextureViewerViewModel();
            DataContext = ViewModel;
            ViewModel.PropertyChanged += OnViewModelPropertyChanged;

            // 変換は命令的に更新するため code-behind で構築(x:Name 参照は Control 系のみ生成される)。
            // transform は ContentRoot に 1 つ(PixelImage / TileSurface は論理座標で Canvas 配置)。
            ContentRoot.RenderTransform = new TransformGroup { Children = { _scale, _translate } };

            Viewport.LayoutUpdated += (_, _) =>
            {
                if (_pendingFit && Viewport.Bounds is { Width: > 0, Height: > 0 })
                {
                    _pendingFit = false;
                    FitToView();
                }
            };
        }


        private void OnViewModelPropertyChanged(object? sender, PropertyChangedEventArgs e)
        {
            switch (e.PropertyName)
            {
                case nameof(TextureViewerViewModel.Display):
                    RebuildBitmap();
                    break;
                case nameof(TextureViewerViewModel.TilingEnabled):
                case nameof(TextureViewerViewModel.AddressMode):
                    UpdateTiling();
                    break;
            }
        }

        private WriteableBitmap? _bitmap; // 現在表示中のビットマップ(タイリングブラシと共有)

        // VM の合成済み BGRA8 バッファを WriteableBitmap に落とす(unsafe 不使用)。
        private void RebuildBitmap()
        {
            TextureDisplayBuffer? display = ViewModel.Display;
            if (display == null)
            {
                _bitmap = null;
                PixelImage.Source = null;
                TileSurface.Fill = null;
                TileSurface.IsVisible = false;
                return;
            }

            var bitmap = new WriteableBitmap(
                new PixelSize(display.Width, display.Height), new Vector(96, 96),
                PixelFormat.Bgra8888, AlphaFormat.Unpremul);
            using (ILockedFramebuffer fb = bitmap.Lock())
            {
                int rowLen = display.Width * 4;
                for (int y = 0; y < display.Height; y++)
                {
                    Marshal.Copy(display.Bgra, y * rowLen, IntPtr.Add(fb.Address, y * fb.RowBytes), rowLen);
                }
            }

            _bitmap = bitmap;
            PixelImage.Source = bitmap;
            // 論理サイズは常に mip0 相当(Stretch=Fill)。下位 mip でも画面上の大きさは変わらず、
            // 少ないテクセルが同じ枠へ引き伸ばされる = 「同サイズのまま粗くなる」表示になる。
            PixelImage.Width = display.BaseWidth;
            PixelImage.Height = display.BaseHeight;
            UpdateTiling();
            UpdateInterpolation();
        }

        /// <summary>
        /// タイリング検査面を組み直す。ピクセルを複製せず ImageBrush の TileMode で 3×3 に並べる
        /// (中央タイル = 元画像の位置。4K でもバッファは選択 mip 1 枚ぶんのまま)。
        /// 繰り返し規則はアセットの Address Mode 準拠: Wrap=Tile / Mirror=FlipXY。Clamp は VM 側で不許可。
        /// </summary>
        private void UpdateTiling()
        {
            TextureDisplayBuffer? display = ViewModel.Display;
            bool tiled = ViewModel.TilingEnabled && display != null && _bitmap != null;
            TileSurface.IsVisible = tiled;
            PixelImage.IsVisible = !tiled;
            if (!tiled || display == null)
            {
                return;
            }

            TileSurface.Width = display.BaseWidth * 3;
            TileSurface.Height = display.BaseHeight * 3;
            Canvas.SetLeft(TileSurface, -display.BaseWidth);
            Canvas.SetTop(TileSurface, -display.BaseHeight);
            TileSurface.Fill = new ImageBrush(_bitmap)
            {
                TileMode = ViewModel.AddressMode == ZenEditor.Core.Assets.TextureAddress.Mirror
                    ? TileMode.FlipXY
                    : TileMode.Tile,
                Stretch = Stretch.Fill,
                // タイル 1 枚 = mip0 論理サイズ(絶対座標)。下位 mip でも枠は不変で粗くなる(単体表示と同じ規約)。
                DestinationRect = new RelativeRect(
                    0, 0, display.BaseWidth, display.BaseHeight, RelativeUnit.Absolute),
            };
        }

        /// <summary>
        /// テクセルが画面 1px 以上に拡大される状況(ズームイン/下位 mip)ではニアレストで描く —
        /// バイリニアでぼかすと mip の粗さ(ブロック感)が見えず、ミップ確認の目的が果たせない。
        /// 縮小側(全体フィット等)は既定の補間のままにしてシマー/エイリアシングを避ける。
        /// </summary>
        private void UpdateInterpolation()
        {
            TextureDisplayBuffer? display = ViewModel.Display;
            if (display == null)
            {
                return;
            }
            double texelScale = _scale.ScaleX * display.BaseWidth / Math.Max(1, display.Width);
            BitmapInterpolationMode mode =
                texelScale >= 1.0 ? BitmapInterpolationMode.None : BitmapInterpolationMode.MediumQuality;
            RenderOptions.SetBitmapInterpolationMode(PixelImage, mode);
            RenderOptions.SetBitmapInterpolationMode(TileSurface, mode);
        }

        private void OnFitClick(object? sender, Avalonia.Interactivity.RoutedEventArgs e) => FitToView();

        private void OnOneToOneClick(object? sender, Avalonia.Interactivity.RoutedEventArgs e) =>
            SetZoom(1.0, ViewCenter());

        private void OnWheel(object? sender, PointerWheelEventArgs e)
        {
            double factor = e.Delta.Y > 0 ? 1.2 : 1.0 / 1.2;
            SetZoom(_scale.ScaleX * factor, e.GetPosition(Viewport));
            e.Handled = true;
        }

        private void OnPressed(object? sender, PointerPressedEventArgs e)
        {
            PointerPoint point = e.GetCurrentPoint(Viewport);
            if (point.Properties.IsLeftButtonPressed || point.Properties.IsMiddleButtonPressed)
            {
                _panning = true;
                _panOrigin = point.Position;
                _panStartX = _translate.X;
                _panStartY = _translate.Y;
                e.Pointer.Capture(Viewport);
            }
        }

        private void OnMoved(object? sender, PointerEventArgs e)
        {
            if (!_panning)
            {
                return;
            }
            Point p = e.GetPosition(Viewport);
            _translate.X = _panStartX + (p.X - _panOrigin.X);
            _translate.Y = _panStartY + (p.Y - _panOrigin.Y);
        }

        private void OnReleased(object? sender, PointerReleasedEventArgs e)
        {
            _panning = false;
            e.Pointer.Capture(null);
        }

        // ピボット(ビューポート座標)を固定したままスケールを変える。
        private void SetZoom(double newScale, Point pivot)
        {
            newScale = Math.Clamp(newScale, 0.02, 64.0);
            double old = _scale.ScaleX;
            if (old <= 0)
            {
                old = 1;
            }
            _translate.X = pivot.X - (pivot.X - _translate.X) * (newScale / old);
            _translate.Y = pivot.Y - (pivot.Y - _translate.Y) * (newScale / old);
            _scale.ScaleX = newScale;
            _scale.ScaleY = newScale;
            UpdateInterpolation();
            ViewModel.ReportZoom(newScale);
        }

        private void FitToView()
        {
            TextureDisplayBuffer? display = ViewModel.Display;
            if (display == null)
            {
                return;
            }
            double vw = Viewport.Bounds.Width;
            double vh = Viewport.Bounds.Height;
            if (vw <= 0 || vh <= 0)
            {
                return;
            }
            // フィットの基準も mip0 論理サイズ(mip 切替でフレーミングが変わらない)。
            double scale = Math.Min(vw / display.BaseWidth, vh / display.BaseHeight);
            scale = Math.Clamp(scale, 0.02, 64.0);
            _scale.ScaleX = scale;
            _scale.ScaleY = scale;
            _translate.X = (vw - display.BaseWidth * scale) / 2.0;
            _translate.Y = (vh - display.BaseHeight * scale) / 2.0;
            UpdateInterpolation();
            ViewModel.ReportZoom(scale);
        }

        private Point ViewCenter() => new(Viewport.Bounds.Width / 2.0, Viewport.Bounds.Height / 2.0);
    }
}
