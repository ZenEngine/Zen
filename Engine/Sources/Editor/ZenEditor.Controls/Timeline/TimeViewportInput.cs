using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Input;

namespace ZenEditor.Controls.Timeline
{
    /// <summary>
    /// <see cref="TimeViewport"/> を共有する各ビュー(ルーラ・カーブ・ドープシート…)に共通の
    /// ズーム/パン操作。ここに集めておくと、どのビューの上で操作しても同じ手触りになる。
    /// <list type="bullet">
    ///   <item>ホイール = カーソル位置を固定してズーム。Shift+ホイール = 横スクロール。</item>
    ///   <item>中ボタン / 右ボタン(または Alt+左)ドラッグ = 横スクロール。</item>
    /// </list>
    /// 縦方向(値軸)の扱いはビューごとに違うので持たない。
    /// </summary>
    public sealed class TimeViewportInput
    {
        /// <summary>ホイール 1 ノッチあたりの拡大率。</summary>
        public double WheelZoomFactor { get; set; } = 1.25;

        /// <summary>Shift+ホイール 1 ノッチあたりのスクロール量(px)。</summary>
        public double WheelPanPixels { get; set; } = 60;

        private bool _panning;
        private double _lastX;
        private Cursor? _cursorBeforePan;

        public bool IsPanning => _panning;

        /// <summary>ホイール処理。処理したら true(呼び出し側で Handled にする)。</summary>
        public bool HandleWheel(TimeViewport viewport, Control sender, PointerWheelEventArgs e)
        {
            double delta = e.Delta.Y != 0 ? e.Delta.Y : e.Delta.X;
            if (delta == 0) { return false; }
            if ((e.KeyModifiers & KeyModifiers.Shift) != 0)
            {
                viewport.Pan(-delta * WheelPanPixels);
                return true;
            }
            double x = e.GetPosition(sender).X;
            double factor = Math.Pow(WheelZoomFactor, delta);
            viewport.ZoomAt(x, factor);
            return true;
        }

        /// <summary>パン開始判定。中ボタン・右ボタン・Alt+左で開始し true。</summary>
        public bool HandlePointerPressed(Control sender, PointerPressedEventArgs e)
        {
            PointerPointProperties props = e.GetCurrentPoint(sender).Properties;
            bool alt = (e.KeyModifiers & KeyModifiers.Alt) != 0;
            if (props.IsMiddleButtonPressed || props.IsRightButtonPressed || (alt && props.IsLeftButtonPressed))
            {
                _panning = true;
                _lastX = e.GetPosition(sender).X;
                _cursorBeforePan = sender.Cursor;
                sender.Cursor = new Cursor(StandardCursorType.Hand);
                e.Pointer.Capture(sender);
                return true;
            }
            return false;
        }

        public bool HandlePointerMoved(TimeViewport viewport, Control sender, PointerEventArgs e)
        {
            if (!_panning) { return false; }
            double x = e.GetPosition(sender).X;
            viewport.Pan(_lastX - x);
            _lastX = x;
            return true;
        }

        public bool HandlePointerReleased(Control sender, PointerReleasedEventArgs e)
        {
            if (!_panning) { return false; }
            _panning = false;
            sender.Cursor = _cursorBeforePan;
            _cursorBeforePan = null;
            if (ReferenceEquals(e.Pointer.Captured, sender))
            {
                e.Pointer.Capture(null);
            }
            return true;
        }

        /// <summary>キャプチャ喪失など。カーソルを戻す。</summary>
        public void CancelPan(Control? sender = null)
        {
            if (_panning && sender != null)
            {
                sender.Cursor = _cursorBeforePan;
                _cursorBeforePan = null;
            }
            _panning = false;
        }
    }
}
