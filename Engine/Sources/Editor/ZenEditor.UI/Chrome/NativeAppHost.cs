using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Platform;
using Avalonia.Threading;

namespace ZenEditor.UI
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

        /// <summary>埋め込みプロセスの PID(未起動/終了済みは null)。デバッガアタッチ用。</summary>
        public int? ProcessId => _process is { HasExited: false } p ? p.Id : null;

        public event Action? StateChanged;

        /// <summary>埋め込んでいたプロセスが終了したとき（埋め込み前後どちらも）。</summary>
        public event Action? Exited;

        private IntPtr _container;
        private IntPtr _embeddedWindow;
        private IntPtr _lastRuntimeWindow; // タブ再表示時の再埋め込み用(Process.MainWindowHandle は非表示窓で 0 を返す)
        private Process? _process;
        private DispatcherTimer? _pollTimer;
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
            // タブ再表示(コントロール再生成): 生存中のプロセスがあれば再埋め込みする(再起動しない)。
            if (_process is { HasExited: false } && _lastRuntimeWindow != IntPtr.Zero && IsWindow(_lastRuntimeWindow))
            {
                Embed(_lastRuntimeWindow);
                ShowWindow(_lastRuntimeWindow, SW_SHOW);
            }
            else
            {
                TryStart();
            }
            return new PlatformHandle(_container, "HWND");
        }

        protected override void DestroyNativeControlCore(IPlatformHandle control)
        {
            if (OperatingSystem.IsWindows())
            {
                // タブ切替等でコントロールが破棄されてもプロセスは殺さない(kill はドックタブの
                // ライフサイクルに委ねない — 明示 Stop()/エディタ終了の Job だけが止める)。
                // 埋め込みだけ解除し、窓は隠して待機させる(再表示で再埋め込み)。
                DetachInput();
                NativeHostSuppression.Changed -= OnSuppressionChanged;
                if (_embeddedWindow != IntPtr.Zero)
                {
                    ShowWindow(_embeddedWindow, SW_HIDE);
                    _embeddedWindow = IntPtr.Zero;
                }
                if (_container != IntPtr.Zero)
                {
                    DestroyWindow(_container);
                    _container = IntPtr.Zero;
                }
                Dispatcher.UIThread.Post(() => StateChanged?.Invoke());
            }
            base.DestroyNativeControlCore(control);
        }

        // Dock ドラッグ中はコンテナごと隠す(下の Avalonia パネルがドロップ先の当たり判定を受ける)。
        private void OnSuppressionChanged(bool active)
        {
            if (OperatingSystem.IsWindows() && _container != IntPtr.Zero)
            {
                ShowWindow(_container, active ? SW_HIDE : SW_SHOW);
            }
        }

        // 埋め込みウィンドウのサイズを要求しない（兄弟ペインを潰さないため）。
        // 実サイズは ArrangeOverride で与えられた領域に追従させる。
        protected override Size MeasureOverride(Size availableSize) => default;

        protected override Size ArrangeOverride(Size finalSize)
        {
            Size result = base.ArrangeOverride(finalSize);
            if (OperatingSystem.IsWindows())
            {
                ResizeEmbedded();
                // base.ArrangeOverride はコンテナ HWND のリサイズをキューするだけで、直後の
                // GetClientRect は旧サイズを返すことがある(最大化のような一段ジャンプで顕著)。
                // その旧サイズで子(ランタイム窓)を MoveWindow すると、子がコンテナより大きいまま
                // 取り残される。子は WS_CLIPCHILDREN で見た目は正常でも、ランタイムは SwapChain/
                // Viewport/SSAO を子のクライアント寸で作るため、実表示領域より大きい解像度で描き
                // 続け高負荷で固定される(手動リサイズで別サイズの WM_SIZE が届くまで治らない)。
                // レイアウト確定後にもう一度、実クライアント矩形へ追従させて過大サイズを解消する。
                Dispatcher.UIThread.Post(ResizeEmbedded, DispatcherPriority.Background);
            }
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
                    // Job Object(kill-on-close)へ入れる。エディタプロセスが理由を問わず終了(通常終了・
                    // クラッシュ・デバッガ停止・kill)すると OS が Job ハンドルを閉じ、子(ランタイム)も
                    // 道連れに kill される。Stop() の明示 Kill は正常時のみなので、その保険。
                    AssignToKillOnCloseJob(_process);

                    _process.EnableRaisingEvents = true;
                    _process.Exited += (_, _) => Dispatcher.UIThread.Post(() =>
                    {
                        DetachInput();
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
            _lastRuntimeWindow = hwnd;
            SetWindowPos(hwnd, IntPtr.Zero, 0, 0, 0, 0,
                SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_NOSIZE | SWP_NOMOVE);
            ResizeEmbedded();
            AttachInput(hwnd);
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

        // 埋め込んだ別プロセス窓へキーボードフォーカス/修飾キー状態(Alt/Ctrl/Shift)が届くよう、
        // エディタ UI スレッドとランタイム窓のスレッドの入力キューを連結する。これをしないと
        // クロスプロセスの子窓はフォーカスを得られず、Alt+ドラッグのカメラ操作が効かない。
        [SupportedOSPlatform("windows")]
        private void AttachInput(IntPtr hwnd)
        {
            DetachInput(); // 取り直し前に前回分を解除。

            uint runtimeThread = GetWindowThreadProcessId(hwnd, out _);
            uint uiThread = GetCurrentThreadId();
            if (runtimeThread != 0 && runtimeThread != uiThread)
            {
                AttachThreadInput(uiThread, runtimeThread, true);
                _attachedUiThread = uiThread;
                _attachedRuntimeThread = runtimeThread;
            }
            SetFocus(hwnd); // 連結後ならクロススレッドでもフォーカスを移せる。
        }

        [SupportedOSPlatform("windows")]
        private void DetachInput()
        {
            if (_attachedRuntimeThread != 0)
            {
                AttachThreadInput(_attachedUiThread, _attachedRuntimeThread, false);
                _attachedUiThread = 0;
                _attachedRuntimeThread = 0;
            }
        }

        // 全 NativeAppHost で共有する kill-on-close Job。ハンドルはエディタプロセスの寿命と一致させ
        // (明示的に閉じない)、プロセス終了時に OS が閉じることで中の子プロセスを道連れに kill させる。
        private static IntPtr _killOnCloseJob;

        [SupportedOSPlatform("windows")]
        private static void AssignToKillOnCloseJob(Process process)
        {
            try
            {
                if (_killOnCloseJob == IntPtr.Zero)
                {
                    IntPtr job = CreateJobObjectW(IntPtr.Zero, null);
                    if (job == IntPtr.Zero)
                    {
                        return;
                    }
                    var info = new JOBOBJECT_EXTENDED_LIMIT_INFORMATION();
                    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
                    int len = Marshal.SizeOf<JOBOBJECT_EXTENDED_LIMIT_INFORMATION>();
                    IntPtr ptr = Marshal.AllocHGlobal(len);
                    try
                    {
                        Marshal.StructureToPtr(info, ptr, false);
                        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, ptr, (uint)len))
                        {
                            CloseHandle(job);
                            return;
                        }
                    }
                    finally
                    {
                        Marshal.FreeHGlobal(ptr);
                    }
                    _killOnCloseJob = job; // 意図的に閉じない(親終了時に OS が閉じ kill-on-close 発火)。
                }
                AssignProcessToJobObject(_killOnCloseJob, process.Handle);
            }
            catch
            {
                // ベストエフォート(通常終了は Stop()/Kill が主経路)。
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
            if (OperatingSystem.IsWindows())
            {
                DetachInput();
            }
            _embeddedWindow = IntPtr.Zero;
            _lastRuntimeWindow = IntPtr.Zero;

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

            _wndProc = ContainerWndProc; // GC で回収されないよう保持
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

        // コンテナの WndProc。WM_SIZE で唯一の子(埋め込み窓)を実クライアント領域へ追従させる。
        // Avalonia の ArrangeOverride 経由ではコンテナの実リサイズが遅延し、最大化のような一段
        // ジャンプで埋め込み窓が旧サイズに取り残されるため、コンテナのサイズ変化を直接の駆動源にする。
        [SupportedOSPlatform("windows")]
        private static IntPtr ContainerWndProc(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam)
        {
            if (msg == WM_SIZE)
            {
                IntPtr child = GetWindow(hWnd, GW_CHILD);
                if (child != IntPtr.Zero)
                {
                    long packed = lParam.ToInt64();
                    int width = (int)(packed & 0xFFFF);
                    int height = (int)((packed >> 16) & 0xFFFF);
                    MoveWindow(child, 0, 0, width, height, true);

                    // 最大化の一段ジャンプでは、この WM_SIZE の後にコンテナが実パネル寸へ
                    // 縮む二段目の変化が起き得る。その確定後にもう一度コンテナの実クライアント
                    // 矩形へ追従させ、子が過大サイズに取り残されない(=ランタイムが実表示領域より
                    // 大きい解像度で描き続けない)よう保証する。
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
                // 子(ランタイム)窓でマウスボタンが押されたら、エディタ UI スレッド側からも
                // キーボードフォーカスを子へ移す。ランタイム側の SetFocus(self) だけだと
                // Avalonia にフォーカスを取り戻され Alt(WM_SYSKEYDOWN)が子へ届かないことがあるため、
                // 親(=このコンテナ, UI スレッド所有)からも再フォーカスして Alt+ドラッグを確実にする。
                uint evt = (uint)(wParam.ToInt64() & 0xFFFF);
                if (evt == WM_LBUTTONDOWN || evt == WM_RBUTTONDOWN || evt == WM_MBUTTONDOWN)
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

        [DllImport("user32.dll", SetLastError = true)]
        private static extern ushort RegisterClassExW(ref WNDCLASSEXW lpwcx);

        [DllImport("user32.dll")]
        private static extern IntPtr DefWindowProcW(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

        [DllImport("gdi32.dll")]
        private static extern IntPtr CreateSolidBrush(uint color);

        // ===== Win32 =====
        private const uint WM_SIZE = 0x0005;
        private const uint WM_PARENTNOTIFY = 0x0210;
        private const uint WM_LBUTTONDOWN = 0x0201;
        private const uint WM_RBUTTONDOWN = 0x0204;
        private const uint WM_MBUTTONDOWN = 0x0207;
        private const uint GW_CHILD = 5;
        private const int GWL_STYLE = -16;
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

        [DllImport("user32.dll")]
        private static extern IntPtr GetWindow(IntPtr hWnd, uint uCmd);

        [DllImport("user32.dll", SetLastError = true)]
        private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

        [DllImport("user32.dll")]
        private static extern bool AttachThreadInput(uint idAttach, uint idAttachTo, bool fAttach);

        [DllImport("user32.dll")]
        private static extern IntPtr SetFocus(IntPtr hWnd);

        [DllImport("user32.dll")]
        private static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);

        [DllImport("user32.dll")]
        private static extern bool IsWindow(IntPtr hWnd);

        [DllImport("kernel32.dll")]
        private static extern uint GetCurrentThreadId();

        // ===== Job Object(kill-on-close)=====
        private const uint JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE = 0x2000;
        private const int JobObjectExtendedLimitInformation = 9;

        [StructLayout(LayoutKind.Sequential)]
        private struct JOBOBJECT_BASIC_LIMIT_INFORMATION
        {
            public long PerProcessUserTimeLimit;
            public long PerJobUserTimeLimit;
            public uint LimitFlags;
            public UIntPtr MinimumWorkingSetSize;
            public UIntPtr MaximumWorkingSetSize;
            public uint ActiveProcessLimit;
            public UIntPtr Affinity;
            public uint PriorityClass;
            public uint SchedulingClass;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct IO_COUNTERS
        {
            public ulong ReadOperationCount;
            public ulong WriteOperationCount;
            public ulong OtherOperationCount;
            public ulong ReadTransferCount;
            public ulong WriteTransferCount;
            public ulong OtherTransferCount;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct JOBOBJECT_EXTENDED_LIMIT_INFORMATION
        {
            public JOBOBJECT_BASIC_LIMIT_INFORMATION BasicLimitInformation;
            public IO_COUNTERS IoInfo;
            public UIntPtr ProcessMemoryLimit;
            public UIntPtr JobMemoryLimit;
            public UIntPtr PeakProcessMemoryUsed;
            public UIntPtr PeakJobMemoryUsed;
        }

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern IntPtr CreateJobObjectW(IntPtr lpJobAttributes, string? lpName);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool SetInformationJobObject(
            IntPtr hJob, int jobObjectInfoClass, IntPtr lpJobObjectInfo, uint cbJobObjectInfoLength);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool AssignProcessToJobObject(IntPtr hJob, IntPtr hProcess);

        [DllImport("kernel32.dll", SetLastError = true)]
        private static extern bool CloseHandle(IntPtr hObject);
    }
}
