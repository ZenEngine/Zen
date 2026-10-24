using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Platform;
using Avalonia.Threading;

namespace ZenEditor.UI
{
    /// <summary>
    /// **既存の**外部プロセス所有ウィンドウ(HWND)を Win32 リペアレントで本コントロール内へ埋め込む
    /// (ランタイムの第 2 窓=アセットプレビュー用)。<see cref="NativeAppHost"/> がプロセス起動込みなのに
    /// 対し、こちらは埋め込みだけを担う。Windows 専用。
    ///
    /// 契約(外部所有ウィンドウ):
    ///  - Attach 時に元の親 HWND / GWL_STYLE / GWL_EXSTYLE を保存し、Detach で**復元**する
    ///    (SetParent は WS_CHILD/WS_POPUP を自動変更しない=スタイルは自前で往復させる)
    ///  - **DestroyWindow やプロセス終了処理は絶対に呼ばない**(窓の寿命はランタイムが持つ)
    ///  - Detach 時は窓を非表示にする(タブ切替で野良トップレベル窓として浮かせない。再表示は
    ///    所有側=ランタイムの Open 要求経由)
    ///  - Attach/Detach は冪等(タブ非アクティブ→再アクティブの往復に耐える)
    /// </summary>
    public sealed class ExternalHwndHost : NativeControlHost
    {
        /// <summary>埋め込み済みか(プレースホルダ制御用)。</summary>
        public bool IsEmbedded => _embeddedWindow != IntPtr.Zero;

        /// <summary>コンテナ HWND が生成済みか(=<see cref="AttachWindow"/> が有効。HostCreated と同義の即値照会)。</summary>
        public bool IsContainerReady => _container != IntPtr.Zero;

        /// <summary>コンテナ生成/破棄・埋め込み状態の変化(ビュー側のプレースホルダ更新用)。</summary>
        public event Action? StateChanged;

        /// <summary>コンテナ HWND が破棄された(タブ非表示/クローズ)。埋め込みは自動 Detach 済み。</summary>
        public event Action? HostDestroyed;

        /// <summary>コンテナ HWND が生成された(タブ表示)。呼び出し側が再 Attach を要求する起点。</summary>
        public event Action? HostCreated;

        private IntPtr _container;
        private IntPtr _embeddedWindow;
        // Detach で復元する元状態(外部所有窓を借りている、が原則)。
        private IntPtr _originalParent;
        private long _originalStyle;
        private long _originalExStyle;
        // AttachThreadInput で連結したスレッド対(0=未連結)。解除時に同じ対で detach する。
        private uint _attachedUiThread;
        private uint _attachedRuntimeThread;

        protected override IPlatformHandle CreateNativeControlCore(IPlatformHandle parent)
        {
            if (!OperatingSystem.IsWindows())
            {
                return base.CreateNativeControlCore(parent);
            }
            _container = CreateContainer(parent.Handle);
            NativeHostSuppression.Changed += OnSuppressionChanged;
            if (NativeHostSuppression.IsActive)
            {
                ShowWindow(_container, SW_HIDE);
            }
            Dispatcher.UIThread.Post(() => { HostCreated?.Invoke(); StateChanged?.Invoke(); });
            return new PlatformHandle(_container, "HWND");
        }

        // Dock ドラッグ中はコンテナごと隠す(NativeAppHost と同じ理由=airspace 回避)。
        private void OnSuppressionChanged(bool active)
        {
            if (OperatingSystem.IsWindows() && _container != IntPtr.Zero)
            {
                ShowWindow(_container, active ? SW_HIDE : SW_SHOW);
            }
        }

        protected override void DestroyNativeControlCore(IPlatformHandle control)
        {
            if (OperatingSystem.IsWindows())
            {
                NativeHostSuppression.Changed -= OnSuppressionChanged;
                DetachWindow();
                if (_container != IntPtr.Zero)
                {
                    DestroyWindow(_container); // コンテナは本コントロール所有(埋め込み窓は破棄しない)
                    _container = IntPtr.Zero;
                }
                Dispatcher.UIThread.Post(() => { HostDestroyed?.Invoke(); StateChanged?.Invoke(); });
            }
            base.DestroyNativeControlCore(control);
        }

        // 埋め込みウィンドウのサイズを要求しない(兄弟ペインを潰さないため)。NativeAppHost と同じ規約。
        protected override Size MeasureOverride(Size availableSize) => default;

        protected override Size ArrangeOverride(Size finalSize)
        {
            Size result = base.ArrangeOverride(finalSize);
            if (OperatingSystem.IsWindows())
            {
                ResizeEmbedded();
                // コンテナの実リサイズはキュー越しで遅延することがある(NativeAppHost と同じ罠)。
                Dispatcher.UIThread.Post(ResizeEmbedded, DispatcherPriority.Background);
            }
            return result;
        }

        /// <summary>外部ウィンドウを埋め込む(冪等。既に同じ HWND なら no-op、別 HWND なら差し替え)。</summary>
        [SupportedOSPlatform("windows")]
        public void AttachWindow(IntPtr hwnd)
        {
            if (_container == IntPtr.Zero || hwnd == IntPtr.Zero || _embeddedWindow == hwnd)
            {
                return;
            }
            DetachWindow();

            // 復元用に元状態を保存してから子窓化する(SetParent はスタイルを自動変更しない)。
            _originalParent = GetParent(hwnd);
            _originalStyle = GetWindowLongPtr(hwnd, GWL_STYLE).ToInt64();
            _originalExStyle = GetWindowLongPtr(hwnd, GWL_EXSTYLE).ToInt64();

            SetParent(hwnd, _container);
            long style = _originalStyle;
            style &= ~(WS_POPUP | WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU);
            style |= WS_CHILD | WS_VISIBLE;
            SetWindowLongPtr(hwnd, GWL_STYLE, new IntPtr(style));
            SetWindowPos(hwnd, IntPtr.Zero, 0, 0, 0, 0,
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_NOSIZE | SWP_NOMOVE);

            _embeddedWindow = hwnd;
            ResizeEmbedded();
            AttachInput(hwnd);
            Dispatcher.UIThread.Post(() => StateChanged?.Invoke());
        }

        /// <summary>埋め込みを解除し、元のスタイル/親へ復元して非表示にする(冪等)。窓は破棄しない。</summary>
        [SupportedOSPlatform("windows")]
        public void DetachWindow()
        {
            if (_embeddedWindow == IntPtr.Zero)
            {
                return;
            }
            IntPtr hwnd = _embeddedWindow;
            _embeddedWindow = IntPtr.Zero;
            DetachInput();

            // 野良トップレベル窓として浮かせない(再表示は所有側=ランタイムの Open 経由)。
            ShowWindow(hwnd, SW_HIDE);
            SetWindowLongPtr(hwnd, GWL_STYLE, new IntPtr(_originalStyle & ~WS_VISIBLE));
            SetWindowLongPtr(hwnd, GWL_EXSTYLE, new IntPtr(_originalExStyle));
            SetParent(hwnd, _originalParent);
            // 位置は画面外へ退避する(生成時の offscreen と同じ規約)。埋め込み中の座標は container 相対
            // (0,0) なので、SWP_NOMOVE で残すと親を外した瞬間スクリーン左上に置かれ、ランタイム側が
            // プール再利用で Show() したとき再埋め込みまでの間、左上に一瞬見えてしまう。
            SetWindowPos(hwnd, IntPtr.Zero, -32000, -32000, 0, 0,
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_NOSIZE);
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

        // 埋め込んだ別プロセス窓へキーボードフォーカス/修飾キーが届くよう入力キューを連結する
        // (NativeAppHost と同じ理由。orbit の Alt+ドラッグに必要)。
        [SupportedOSPlatform("windows")]
        private void AttachInput(IntPtr hwnd)
        {
            DetachInput();
            uint runtimeThread = GetWindowThreadProcessId(hwnd, out _);
            uint uiThread = GetCurrentThreadId();
            if (runtimeThread != 0 && runtimeThread != uiThread)
            {
                AttachThreadInput(uiThread, runtimeThread, true);
                _attachedUiThread = uiThread;
                _attachedRuntimeThread = runtimeThread;
            }
            SetFocus(hwnd);
        }

        [SupportedOSPlatform("windows")]
        private void DetachInput()
        {
            // AttachThreadInput の解除は**しない**: 同じ (エディタUI, ランタイム) スレッド対を
            // NativeAppHost(メインビューポート)も連結しており、ref-count されない API のため
            // こちらの false がメイン側の連結ごと切ってしまう(=タブを閉じるとメインの Alt+ドラッグが
            // 死ぬ)。対の寿命はメインビューポート側に委ね、ここは記録だけ捨てる。
            _attachedUiThread = 0;
            _attachedRuntimeThread = 0;
        }

        // 暗い背景のコンテナ用ウィンドウクラス(NativeAppHost とは独立に登録)。
        private static WndProcDelegate? _wndProc;
        private static ushort _classAtom;
        private const string ContainerClassName = "ZenExternalHwndHost";

        [SupportedOSPlatform("windows")]
        private static void EnsureWindowClass()
        {
            if (_classAtom != 0)
            {
                return;
            }
            _wndProc = ContainerWndProc;
            var wc = new WNDCLASSEXW
            {
                cbSize = (uint)Marshal.SizeOf<WNDCLASSEXW>(),
                lpfnWndProc = Marshal.GetFunctionPointerForDelegate(_wndProc),
                hbrBackground = CreateSolidBrush(0x001A1815),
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

        // コンテナの WndProc(NativeAppHost と同じ: WM_SIZE で子を追従、クリックで子へフォーカス)。
        [SupportedOSPlatform("windows")]
        private static IntPtr ContainerWndProc(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam)
        {
            if (msg == WM_SIZE)
            {
                IntPtr child = GetWindow(hWnd, GW_CHILD);
                if (child != IntPtr.Zero)
                {
                    long packed = lParam.ToInt64();
                    MoveWindow(child, 0, 0, (int)(packed & 0xFFFF), (int)((packed >> 16) & 0xFFFF), true);
                    IntPtr container = hWnd;
                    Dispatcher.UIThread.Post(() =>
                    {
                        IntPtr c = GetWindow(container, GW_CHILD);
                        if (c != IntPtr.Zero && GetClientRect(container, out RECT rc))
                        {
                            MoveWindow(c, 0, 0, rc.Right - rc.Left, rc.Bottom - rc.Top, true);
                        }
                    }, DispatcherPriority.Background);
                }
            }
            else if (msg == WM_PARENTNOTIFY)
            {
                uint evt = (uint)(wParam.ToInt64() & 0xFFFF);
                if (evt is WM_LBUTTONDOWN or WM_RBUTTONDOWN or WM_MBUTTONDOWN)
                {
                    IntPtr child = GetWindow(hWnd, GW_CHILD);
                    if (child != IntPtr.Zero)
                    {
                        SetFocus(child);
                    }
                }
            }
            return DefWindowProcW(hWnd, msg, wParam, lParam);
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

        // ===== Win32 =====
        private const uint WM_SIZE = 0x0005;
        private const uint WM_PARENTNOTIFY = 0x0210;
        private const uint WM_LBUTTONDOWN = 0x0201;
        private const uint WM_RBUTTONDOWN = 0x0204;
        private const uint WM_MBUTTONDOWN = 0x0207;
        private const uint GW_CHILD = 5;
        private const int GWL_STYLE = -16;
        private const int GWL_EXSTYLE = -20;
        private const int SW_HIDE = 0;
        private const int SW_SHOW = 5;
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

        [DllImport("user32.dll", SetLastError = true)]
        private static extern ushort RegisterClassExW(ref WNDCLASSEXW lpwcx);

        [DllImport("user32.dll")]
        private static extern IntPtr DefWindowProcW(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

        [DllImport("gdi32.dll")]
        private static extern IntPtr CreateSolidBrush(uint color);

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
        private static extern IntPtr GetParent(IntPtr hWnd);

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

        [DllImport("user32.dll")]
        private static extern IntPtr GetWindow(IntPtr hWnd, uint uCmd);

        [DllImport("user32.dll")]
        private static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

        [DllImport("user32.dll")]
        private static extern bool AttachThreadInput(uint idAttach, uint idAttachTo, bool fAttach);

        [DllImport("user32.dll")]
        private static extern IntPtr SetFocus(IntPtr hWnd);

        [DllImport("kernel32.dll")]
        private static extern uint GetCurrentThreadId();
    }
}
