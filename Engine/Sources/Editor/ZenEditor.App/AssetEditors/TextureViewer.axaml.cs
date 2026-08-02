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
            PixelImage.RenderTransform = new TransformGroup { Children = { _scale, _translate } };

            Viewport.LayoutUpdated += (_, _) =>
            {
                if (_pendingFit && Viewport.Bounds is { Width: > 0, Height: > 0 })
                {
                    _pendingFit = false;
                    FitToView();
                }
            };
        }

        /// <summary>表示する画像を差し替える(RGBA8・左上原点・長さ = w*h*4)。表示はビューにフィット。</summary>
        public void SetImage(int width, int height, byte[] rgba, bool hasMips = true)
        {
            ViewModel.SetImage(width, height, rgba, hasMips);

            if (Viewport.Bounds is { Width: > 0, Height: > 0 })
            {
                FitToView();
            }
            else
            {
                _pendingFit = true; // レイアウト確定後に LayoutUpdated でフィット
            }
        }

        /// <summary>mip の有無を切り替える(MipGen 設定の編集に追従)。</summary>
        public void SetHasMips(bool hasMips) => ViewModel.SetHasMips(hasMips);

        private void OnViewModelPropertyChanged(object? sender, PropertyChangedEventArgs e)
        {
            if (e.PropertyName == nameof(TextureViewerViewModel.Display))
            {
                RebuildBitmap();
            }
        }

        // VM の合成済み BGRA8 バッファを WriteableBitmap に落とす(unsafe 不使用)。
        private void RebuildBitmap()
        {
            TextureDisplayBuffer? display = ViewModel.Display;
            if (display == null)
            {
                PixelImage.Source = null;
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

            PixelImage.Source = bitmap;
            PixelImage.Width = display.Width;
            PixelImage.Height = display.Height;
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
            double scale = Math.Min(vw / display.Width, vh / display.Height);
            scale = Math.Clamp(scale, 0.02, 64.0);
            _scale.ScaleX = scale;
            _scale.ScaleY = scale;
            _translate.X = (vw - display.Width * scale) / 2.0;
            _translate.Y = (vh - display.Height * scale) / 2.0;
            ViewModel.ReportZoom(scale);
        }

        private Point ViewCenter() => new(Viewport.Bounds.Width / 2.0, Viewport.Bounds.Height / 2.0);
    }
}
