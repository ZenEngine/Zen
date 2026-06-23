using System;
using System.Runtime.InteropServices;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;
using Avalonia.Layout;
using Avalonia.Media;
using Avalonia.Media.Imaging;
using Avalonia.Platform;

namespace ZenEditor.App.AssetEditors
{
    /// <summary>表示するチャンネル。単色は grayscale、RGBA はアルファをチェッカー背景に合成。</summary>
    public enum TextureChannelView
    {
        Rgb,
        Rgba,
        R,
        G,
        B,
        A,
    }

    /// <summary>
    /// RGBA8 ピクセルのテクスチャビューア。ホイールでズーム(カーソル基準)、ドラッグでパン、
    /// RGB/RGBA/R/G/B/A の表示切替。チャンネル分離は CPU で WriteableBitmap を作り直す(unsafe 不使用)。
    /// </summary>
    public sealed class TextureViewer : UserControl
    {
        private readonly Avalonia.Controls.Image _image = new() { Stretch = Stretch.None };
        private readonly Border _viewport;
        private readonly ScaleTransform _scale = new(1, 1);
        private readonly TranslateTransform _translate = new(0, 0);
        private readonly TextBlock _status = new();

        private byte[]? _rgba;
        private int _width;
        private int _height;
        private TextureChannelView _channel = TextureChannelView.Rgb;

        private bool _pendingFit;
        private bool _panning;
        private Point _panOrigin;
        private double _panStartX;
        private double _panStartY;

        public TextureViewer()
        {
            _image.RenderTransform = new TransformGroup { Children = { _scale, _translate } };
            _image.RenderTransformOrigin = RelativePoint.TopLeft;
            _image.HorizontalAlignment = HorizontalAlignment.Left;
            _image.VerticalAlignment = VerticalAlignment.Top;

            _viewport = new Border
            {
                Background = MakeCheckerboard(),
                ClipToBounds = true,
                Child = _image,
            };
            _viewport.PointerWheelChanged += OnWheel;
            _viewport.PointerPressed += OnPressed;
            _viewport.PointerMoved += OnMoved;
            _viewport.PointerReleased += OnReleased;
            _viewport.LayoutUpdated += (_, _) =>
            {
                if (_pendingFit && _viewport.Bounds is { Width: > 0, Height: > 0 })
                {
                    _pendingFit = false;
                    FitToView();
                }
            };

            var toolbar = new StackPanel
            {
                Orientation = Orientation.Horizontal,
                Spacing = 4,
                Margin = new Thickness(6, 4),
                VerticalAlignment = VerticalAlignment.Center,
            };
            foreach ((string label, TextureChannelView mode) in new[]
            {
                ("RGB", TextureChannelView.Rgb),
                ("RGBA", TextureChannelView.Rgba),
                ("R", TextureChannelView.R),
                ("G", TextureChannelView.G),
                ("B", TextureChannelView.B),
                ("A", TextureChannelView.A),
            })
            {
                TextureChannelView captured = mode;
                var btn = new Button { Content = label, Padding = new Thickness(8, 2) };
                btn.Click += (_, _) => SetChannel(captured);
                toolbar.Children.Add(btn);
            }

            var fit = new Button { Content = "Fit", Padding = new Thickness(8, 2) };
            fit.Click += (_, _) => FitToView();
            var oneToOne = new Button { Content = "1:1", Padding = new Thickness(8, 2) };
            oneToOne.Click += (_, _) => SetZoom(1.0, ViewCenter());
            toolbar.Children.Add(fit);
            toolbar.Children.Add(oneToOne);

            _status.Margin = new Thickness(10, 0);
            _status.VerticalAlignment = VerticalAlignment.Center;
            toolbar.Children.Add(_status);

            var root = new Grid { RowDefinitions = new RowDefinitions("Auto,*") };
            Grid.SetRow(toolbar, 0);
            Grid.SetRow(_viewport, 1);
            root.Children.Add(toolbar);
            root.Children.Add(_viewport);
            Content = root;
            UpdateStatus();
        }

        /// <summary>表示する画像を差し替える(RGBA8・左上原点・長さ = w*h*4)。</summary>
        public void SetImage(int width, int height, byte[] rgba)
        {
            _width = width;
            _height = height;
            _rgba = rgba;
            Rebuild();

            if (_viewport.Bounds is { Width: > 0, Height: > 0 })
            {
                FitToView();
            }
            else
            {
                _pendingFit = true; // レイアウト確定後に LayoutUpdated でフィット
            }
        }

        private void SetChannel(TextureChannelView channel)
        {
            _channel = channel;
            Rebuild();
        }

        private void Rebuild()
        {
            if (_rgba == null || _width <= 0 || _height <= 0 || _rgba.Length < _width * _height * 4)
            {
                _image.Source = null;
                UpdateStatus();
                return;
            }

            // ソース RGBA8 → 表示用 BGRA8(チャンネルモードを反映)。
            byte[] dst = new byte[_width * _height * 4];
            for (int i = 0; i < _width * _height; i++)
            {
                int s = i * 4;
                byte r = _rgba[s], g = _rgba[s + 1], b = _rgba[s + 2], a = _rgba[s + 3];
                byte ob, og, or8, oa;
                switch (_channel)
                {
                    case TextureChannelView.Rgba: ob = b; og = g; or8 = r; oa = a; break;
                    case TextureChannelView.R: ob = og = or8 = r; oa = 255; break;
                    case TextureChannelView.G: ob = og = or8 = g; oa = 255; break;
                    case TextureChannelView.B: ob = og = or8 = b; oa = 255; break;
                    case TextureChannelView.A: ob = og = or8 = a; oa = 255; break;
                    default: ob = b; og = g; or8 = r; oa = 255; break; // Rgb
                }
                int d = i * 4;
                dst[d] = ob;
                dst[d + 1] = og;
                dst[d + 2] = or8;
                dst[d + 3] = oa;
            }

            var bitmap = new WriteableBitmap(
                new PixelSize(_width, _height), new Vector(96, 96), PixelFormat.Bgra8888, AlphaFormat.Unpremul);
            using (ILockedFramebuffer fb = bitmap.Lock())
            {
                int rowLen = _width * 4;
                for (int y = 0; y < _height; y++)
                {
                    Marshal.Copy(dst, y * rowLen, IntPtr.Add(fb.Address, y * fb.RowBytes), rowLen);
                }
            }

            _image.Source = bitmap;
            _image.Width = _width;
            _image.Height = _height;
            UpdateStatus();
        }

        private void OnWheel(object? sender, PointerWheelEventArgs e)
        {
            double factor = e.Delta.Y > 0 ? 1.2 : 1.0 / 1.2;
            SetZoom(_scale.ScaleX * factor, e.GetPosition(_viewport));
            e.Handled = true;
        }

        private void OnPressed(object? sender, PointerPressedEventArgs e)
        {
            PointerPoint point = e.GetCurrentPoint(_viewport);
            if (point.Properties.IsLeftButtonPressed || point.Properties.IsMiddleButtonPressed)
            {
                _panning = true;
                _panOrigin = point.Position;
                _panStartX = _translate.X;
                _panStartY = _translate.Y;
                e.Pointer.Capture(_viewport);
            }
        }

        private void OnMoved(object? sender, PointerEventArgs e)
        {
            if (!_panning)
            {
                return;
            }
            Point p = e.GetPosition(_viewport);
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
            UpdateStatus();
        }

        private void FitToView()
        {
            if (_width <= 0 || _height <= 0)
            {
                return;
            }
            double vw = _viewport.Bounds.Width;
            double vh = _viewport.Bounds.Height;
            if (vw <= 0 || vh <= 0)
            {
                return;
            }
            double scale = Math.Min(vw / _width, vh / _height);
            scale = Math.Clamp(scale, 0.02, 64.0);
            _scale.ScaleX = scale;
            _scale.ScaleY = scale;
            _translate.X = (vw - _width * scale) / 2.0;
            _translate.Y = (vh - _height * scale) / 2.0;
            UpdateStatus();
        }

        private Point ViewCenter() => new(_viewport.Bounds.Width / 2.0, _viewport.Bounds.Height / 2.0);

        private void UpdateStatus()
        {
            _status.Text = _width > 0
                ? $"{_width} × {_height}    {_scale.ScaleX * 100.0:0}%    {_channel}"
                : "(no image)";
        }

        private static IBrush MakeCheckerboard()
        {
            var dark = new SolidColorBrush(Color.FromRgb(60, 60, 60));
            var light = new SolidColorBrush(Color.FromRgb(92, 92, 92));
            var drawing = new DrawingGroup
            {
                Children =
                {
                    new GeometryDrawing { Brush = dark, Geometry = new RectangleGeometry(new Rect(0, 0, 16, 16)) },
                    new GeometryDrawing { Brush = light, Geometry = new RectangleGeometry(new Rect(0, 0, 8, 8)) },
                    new GeometryDrawing { Brush = light, Geometry = new RectangleGeometry(new Rect(8, 8, 8, 8)) },
                },
            };
            return new DrawingBrush
            {
                Drawing = drawing,
                TileMode = TileMode.Tile,
                DestinationRect = new RelativeRect(0, 0, 16, 16, RelativeUnit.Absolute),
                Stretch = Stretch.None,
            };
        }
    }
}
