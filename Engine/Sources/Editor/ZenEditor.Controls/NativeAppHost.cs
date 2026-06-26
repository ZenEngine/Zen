using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Platform;
using Avalonia.Threading;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 外部 exe を起動し、その最上位ウィンドウを Win32 リペアレントで本コントロール内へ
    /// 埋め込む（ゲームランタイムのビューポート用）。Windows 専用。
    /// </summary>
    public sealed class NativeAppHost : NativeControlHost
    {
        public string? ExePath { get; set; }
        public string? Arguments { get; set; }
        public string? WorkingDirectory { get; set; }

        /// <summary>埋め込み済みか（ViewportView のプレースホルダ制御用）。</summary>
        public bool IsEmbedded => _embeddedWindow != IntPtr.Zero;

        public event Action? StateChanged;

        /// <summary>埋め込んでいたプロセスが終了したとき（埋め込み前後どちらも）。</summary>
        public event Action? Exited;

        private IntPtr _container;
        private IntPtr _embeddedWindow;
        private Process? _process;
        private DispatcherTimer? _pollTimer;

        protected override IPlatformHandle CreateNativeControlCore(IPlatformHandle parent)
        {
            if (!OperatingSystem.IsWindows())
            {
                return base.CreateNativeControlCore(parent);
            }

            _container = CreateContainer(parent.Handle);
            TryStart();
            return new PlatformHandle(_container, "HWND");
        }

        protected override void DestroyNativeControlCore(IPlatformHandle control)
        {
            Stop();
            if (OperatingSystem.IsWindows() && _container != IntPtr.Zero)
            {
                DestroyWindow(_container);
                _container = IntPtr.Zero;
            }
            base.DestroyNativeControlCore(control);
        }

        // 埋め込みウィンドウのサイズを要求しない（兄弟ペインを潰さないため）。
        // 実サイズは ArrangeOverride で与えられた領域に追従させる。
        protected override Size MeasureOverride(Size availableSize) => default;

        protected override Size ArrangeOverride(Size finalSize)
        {
            Size result = base.ArrangeOverride(finalSize);
            ResizeEmbedded();
            return result;
        }

        [SupportedOSPlatform("windows")]
        private void TryStart()
        {
            if (_process is { HasExited: false })
            {
                return;
            }
            if (string.IsNullOrEmpty(ExePath) || !File.Exists(ExePath))
            {
                return;
            }

            try
            {
                var psi = new ProcessStartInfo
                {
                    FileName = ExePath,
                    Arguments = Arguments ?? string.Empty,
                    WorkingDirectory = string.IsNullOrEmpty(WorkingDirectory)
                        ? Path.GetDirectoryName(ExePath) ?? string.Empty
                        : WorkingDirectory,
                    UseShellExecute = false,
                };
                _process = Process.Start(psi);
                if (_process != null)
                {
                    _process.EnableRaisingEvents = true;
                    _process.Exited += (_, _) => Dispatcher.UIThread.Post(() =>
                    {
                        _embeddedWindow = IntPtr.Zero;
                        Exited?.Invoke();
                    });
                }
            }
            catch
            {
                _process = null;
                return;
            }

            // 子ウィンドウが生成されるまでポーリングして埋め込む。
            _pollTimer = new DispatcherTimer { Interval = TimeSpan.FromMilliseconds(150) };
            int attempts = 0;
            _pollTimer.Tick += (_, _) =>
            {
                attempts++;
                if (_process == null || _process.HasExited || attempts > 200)
                {
                    _pollTimer!.Stop();
                    if (_process is { HasExited: true })
                    {
                        Dispatcher.UIThread.Post(() => Exited?.Invoke());
                    }
                    return;
                }

                _process.Refresh();
                IntPtr hwnd = _process.MainWindowHandle;
                if (hwnd != IntPtr.Zero)
                {
                    _pollTimer!.Stop();
                    Embed(hwnd);
                }
            };
            _pollTimer.Start();
        }

        [SupportedOSPlatform("windows")]
        private void Embed(IntPtr hwnd)
        {
            if (_container == IntPtr.Zero)
            {
                return;
            }

            SetParent(hwnd, _container);

            long style = GetWindowLongPtr(hwnd, GWL_STYLE).ToInt64();
            style &= ~(WS_POPUP | WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU);
            style |= WS_CHILD | WS_VISIBLE;
            SetWindowLongPtr(hwnd, GWL_STYLE, new IntPtr(style));

            _embeddedWindow = hwnd;
            SetWindowPos(hwnd, IntPtr.Zero, 0, 0, 0, 0,
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_NOSIZE | SWP_NOMOVE);
            ResizeEmbedded();
            Dispatcher.UIThread.Post(() => StateChanged?.Invoke());
        }

        [SupportedOSPlatform("windows")]
        private void ResizeEmbedded()
        {
            if (_embeddedWindow == IntPtr.Zero || _container == IntPtr.Zero)
            {
                return;
            }
            if (GetClientRect(_container, out RECT rc))
            {
                MoveWindow(_embeddedWindow, 0, 0, rc.Right - rc.Left, rc.Bottom - rc.Top, true);
            }
        }

        /// <summary>埋め込み対象を（再）起動する。アタッチ済みでのみ有効。</summary>
        public void Start()
        {
            if (OperatingSystem.IsWindows() && _container != IntPtr.Zero)
            {
                TryStart();
            }
        }

        public void Restart()
        {
            Stop();
            Start();
        }

        public void Stop()
        {
            _pollTimer?.Stop();
            _pollTimer = null;
            _embeddedWindow = IntPtr.Zero;

            if (_process != null)
            {
                try
                {
                    if (!_process.HasExited)
                    {
                        _process.Kill(entireProcessTree: true);
                    }
                }
                catch { /* best effort */ }
                _process.Dispose();
                _process = null;
            }
            StateChanged?.Invoke();
        }

        // 暗い背景のコンテナ用ウィンドウクラスを 1 度だけ登録する。
        private static WndProcDelegate? _wndProc;
        private static ushort _classAtom;
        private const string ContainerClassName = "ZenViewportHost";

        [SupportedOSPlatform("windows")]
        private static void EnsureWindowClass()
        {
            if (_classAtom != 0)
            {
                return;
            }

            _wndProc = DefWindowProcW; // GC で回収されないよう保持
            var wc = new WNDCLASSEXW
            {
                cbSize = (uint)Marshal.SizeOf<WNDCLASSEXW>(),
                lpfnWndProc = Marshal.GetFunctionPointerForDelegate(_wndProc),
                hbrBackground = CreateSolidBrush(0x001A1815), // COLORREF 0x00BBGGRR ≒ #1A1815
                lpszClassName = ContainerClassName,
            };
            _classAtom = RegisterClassExW(ref wc);
        }

        [SupportedOSPlatform("windows")]
        private static IntPtr CreateContainer(IntPtr parent)
        {
            EnsureWindowClass();
            return CreateWindowExW(
                0, ContainerClassName, null,
                WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN,
                0, 0, 0, 0, parent, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
        }

        private delegate IntPtr WndProcDelegate(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

        [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
        private struct WNDCLASSEXW
        {
            public uint cbSize;
            public uint style;
            public IntPtr lpfnWndProc;
            public int cbClsExtra;
            public int cbWndExtra;
            public IntPtr hInstance;
            public IntPtr hIcon;
            public IntPtr hCursor;
            public IntPtr hbrBackground;
            [MarshalAs(UnmanagedType.LPWStr)] public string? lpszMenuName;
            [MarshalAs(UnmanagedType.LPWStr)] public string? lpszClassName;
            public IntPtr hIconSm;
        }

        [DllImport("user32.dll", SetLastError = true)]
        private static extern ushort RegisterClassExW(ref WNDCLASSEXW lpwcx);

        [DllImport("user32.dll")]
        private static extern IntPtr DefWindowProcW(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

        [DllImport("gdi32.dll")]
        private static extern IntPtr CreateSolidBrush(uint color);

        // ===== Win32 =====
        private const int GWL_STYLE = -16;
        private const long WS_CHILD = 0x40000000L;
        private const long WS_VISIBLE = 0x10000000L;
        private const long WS_POPUP = 0x80000000L;
        private const long WS_CAPTION = 0x00C00000L;
        private const long WS_THICKFRAME = 0x00040000L;
        private const long WS_MINIMIZEBOX = 0x00020000L;
        private const long WS_MAXIMIZEBOX = 0x00010000L;
        private const long WS_SYSMENU = 0x00080000L;
        private const long WS_CLIPCHILDREN = 0x02000000L;

        private const uint SWP_NOSIZE = 0x0001;
        private const uint SWP_NOMOVE = 0x0002;
        private const uint SWP_NOZORDER = 0x0004;
        private const uint SWP_NOACTIVATE = 0x0010;
        private const uint SWP_FRAMECHANGED = 0x0020;

        [StructLayout(LayoutKind.Sequential)]
        private struct RECT { public int Left, Top, Right, Bottom; }

        [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
        private static extern IntPtr CreateWindowExW(
            uint dwExStyle, string lpClassName, string? lpWindowName, long dwStyle,
            int x, int y, int nWidth, int nHeight,
            IntPtr hWndParent, IntPtr hMenu, IntPtr hInstance, IntPtr lpParam);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool DestroyWindow(IntPtr hWnd);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern IntPtr SetParent(IntPtr hWndChild, IntPtr hWndNewParent);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool MoveWindow(IntPtr hWnd, int X, int Y, int nWidth, int nHeight, bool bRepaint);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool GetClientRect(IntPtr hWnd, out RECT lpRect);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern bool SetWindowPos(IntPtr hWnd, IntPtr hWndInsertAfter,
            int X, int Y, int cx, int cy, uint uFlags);

        [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW", SetLastError = true)]
        private static extern IntPtr GetWindowLongPtr(IntPtr hWnd, int nIndex);

        [DllImport("user32.dll", EntryPoint = "SetWindowLongPtrW", SetLastError = true)]
        private static extern IntPtr SetWindowLongPtr(IntPtr hWnd, int nIndex, IntPtr dwNewLong);
    }
}
