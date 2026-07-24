using System;
using System.Collections.Generic;
using Avalonia.Threading;
using ZenEditor.App.ViewModels;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.Controls;
using ZenEditor.Ipc;

namespace ZenEditor.App.Viewport
{
    /// <summary>プレビュー窓シェル(合成ルートが Views を生成して渡す。サービスは Views を知らない)。</summary>
    public interface IPreviewWindowShell
    {
        ulong SessionId { get; }
        void Activate();
        void Close();
        event Action? Closed;
    }

    /// <summary>
    /// アセット(StaticMesh)プレビューの司令塔(**複数窓対応**。UE の各アセットエディタが独立窓を持つのと同型)。
    /// 1 メッシュ = 1 窓を sessionId で採番し、各窓は固有の VM/ExternalHwndHost/ランタイムセッションを持つ。
    ///  - Open(asset): 既に開いている同アセットの窓があれば前面化、無ければ新窓を生成
    ///  - **埋め込みの順序契約**: ランタイムの第 2 窓 HWND は MeshPreviewReady(sessionId) で届くが、
    ///    エディタ側コンテナ(ExternalHwndHost)の生成は非同期。どちらが先でも埋め込めるよう
    ///    「hwnd を保留 → コンテナ準備完了(HostCreated)or Ready 受信の遅い方で AttachWindow」する。
    ///  - 窓クローズ → CloseMeshPreview(sessionId)(ランタイムは窓をプールへ返す)
    /// </summary>
    public sealed class MeshPreviewService
    {
        private const uint TextureCubeTypeId = 0x43584554u; // 'TEXC'(TextureCubeAsset)

        private readonly RuntimeChannel _channel;
        private readonly ViewportService _viewport;
        private readonly SceneSyncService _sync;
        private readonly IAssetRegistry _registry;
        private readonly ILogService _log;      // 開けない理由を Output Log へ(無言の early-return を残さない)

        private sealed class Window
        {
            public required ulong SessionId { get; init; }
            public required MeshPreviewViewModel ViewModel { get; init; }
            public required IPreviewWindowShell Shell { get; init; }
            public AssetId Asset { get; set; }
            public ExternalHwndHost? Host { get; set; }
            public IntPtr PendingHwnd { get; set; }   // ランタイムから届いた埋め込み対象(コンテナ準備待ち)
            public bool OpenSent { get; set; }         // OpenMeshPreview 送信済み(重複送信の抑止)
        }

        private readonly Dictionary<ulong, Window> _windows = new();
        private readonly Dictionary<AssetId, ulong> _byAsset = new();
        private ulong _sessionCounter;
        private ulong _requestCounter;

        /// <summary>窓(VM 込み)を生成して表示する(合成ルートが配線)。sessionId は VM へ設定済みで渡す。</summary>
        public Func<ulong, (MeshPreviewViewModel ViewModel, IPreviewWindowShell Shell)>? WindowFactory { get; set; }

        public MeshPreviewService(RuntimeChannel channel, ViewportService viewport, SceneSyncService sync,
            IAssetRegistry registry, ILogService log)
        {
            _channel = channel;
            _viewport = viewport;
            _sync = sync;
            _registry = registry;
            _log = log;

            // ランタイム(再)接続時: コンテナ準備済みでまだ Open 未送信の窓へ送る。
            _channel.RuntimeConnected += () => Dispatcher.UIThread.Post(() =>
            {
                foreach (Window window in _windows.Values)
                {
                    TrySendOpen(window);
                }
            });

            _channel.MeshPreviewReadyReceived += (sessionId, hwnd) => Dispatcher.UIThread.Post(() =>
            {
                if (hwnd == 0 || !_windows.TryGetValue(sessionId, out Window? window))
                {
                    return; // 未知/破棄済みセッション(閉じた窓の遅延 Ready)は破棄
                }
                window.PendingHwnd = new IntPtr(unchecked((long)hwnd));
                TryAttach(window); // コンテナが未生成なら HostCreated 時に再試行される
            });
        }

        /// <summary>StaticMesh をプレビューする(ダブルクリックの入口。UI スレッド)。</summary>
        public void Open(AssetId assetId)
        {
            // 無言で何も起きない状態を作らない: 開けない理由は必ず Output Log へ出す。
            if (!assetId.IsValid)
            {
                _log.Log(LogLevel.Warning,
                    "StaticMesh プレビューを開けません: AssetId が無効です(スキャン未完了/ヘッダ未読の可能性)", "MeshPreview");
                return;
            }
            if (WindowFactory == null)
            {
                _log.Log(LogLevel.Error, "StaticMesh プレビューを開けません: WindowFactory 未設定(合成ルートの配線漏れ)", "MeshPreview");
                return;
            }

            // 既に同じアセットの窓が開いていれば前面化(UE 流。窓を増やさない)。
            if (_byAsset.TryGetValue(assetId, out ulong existing) && _windows.TryGetValue(existing, out Window? open))
            {
                open.Shell.Activate();
                return;
            }

            ulong sessionId = ++_sessionCounter;
            MeshPreviewViewModel vm;
            IPreviewWindowShell shell;
            try
            {
                (vm, shell) = WindowFactory(sessionId);
            }
            catch (Exception e)
            {
                // 窓の構築が失敗すると「ダブルクリックしても何も出ない」になる。原因を必ず可視化する。
                _log.Log(LogLevel.Error, $"StaticMesh プレビュー窓の生成に失敗しました: {e}", "MeshPreview");
                return;
            }
            // 窓生成(DataContext 設定)で VM の AttachHost が走り Host が捕捉済み。ここで初めて引く
            // (RegisterHost を窓構築中に呼ぶと _windows 未登録で取りこぼす旧バグの回避)。
            var window = new Window
            {
                SessionId = sessionId,
                ViewModel = vm,
                Shell = shell,
                Asset = assetId,
                Host = vm.Host,
            };
            _windows[sessionId] = window;
            _byAsset[assetId] = sessionId;

            shell.Closed += () => Dispatcher.UIThread.Post(() => OnWindowClosed(sessionId));
            vm.ShowAsset(assetId); // 詳細パネル(MaterialSlots)を読み込む

            // ランタイムを先に起こす(窓/コンテナの初期化と並行)。
            if (!_viewport.IsRunning)
            {
                _viewport.Start();
            }

            // コンテナ準備完了で Open 送信 + 保留 hwnd の埋め込み。既に準備済みなら即座に。
            if (window.Host != null)
            {
                window.Host.HostCreated += () => Dispatcher.UIThread.Post(() =>
                {
                    TrySendOpen(window);
                    TryAttach(window);
                });
                if (window.Host.IsContainerReady)
                {
                    TrySendOpen(window);
                    TryAttach(window);
                }
            }

            // 新規窓も明示的に前面化する(dedup パスと同じ)。埋め込みビューポートがフォアグラウンドを
            // 持っている状況では Show だけだと背面に開くことがある。
            shell.Activate();
        }

        private void TrySendOpen(Window window)
        {
            if (window.OpenSent || window.Host is not { IsContainerReady: true } || !_viewport.IsRunning)
            {
                return; // コンテナ or ランタイム未準備。準備が整った側の契機で再入する
            }
            window.OpenSent = true;
            SendOpen(window.SessionId, window.Asset);
        }

        private static void TryAttach(Window window)
        {
            if (window.PendingHwnd != IntPtr.Zero && window.Host is { IsContainerReady: true } host
                && OperatingSystem.IsWindows())
            {
                host.AttachWindow(window.PendingHwnd); // 冪等(既に同じ HWND なら no-op)
            }
        }

        private void OnWindowClosed(ulong sessionId)
        {
            if (!_windows.TryGetValue(sessionId, out Window? window))
            {
                return;
            }
            _ = _channel.SendCloseMeshPreviewAsync(sessionId); // ランタイムは窓をプールへ返す
            window.ViewModel.Detach(); // DirtyChanged 購読の解除(VM は窓ごと=リーク防止)
            _windows.Remove(sessionId);
            if (_byAsset.TryGetValue(window.Asset, out ulong owner) && owner == sessionId)
            {
                _byAsset.Remove(window.Asset);
            }
        }

        private void SendOpen(ulong sessionId, AssetId assetId)
        {
            // cooked パス+依存(メッシュヘッダ ImportMap のマテリアル等)の登録。既存の deps-first/
            // dedupe/非同期 cook キューが再帰的に面倒を見る。登録が Open より遅れて届いても
            // ランタイム側が再試行(Prefetch リトライ)して拾う。
            _sync.EnsureAssetPathRegistered(assetId);

            ulong requestId = ++_requestCounter;
            _ = _channel.SendOpenMeshPreviewAsync(sessionId, requestId, assetId.Low, assetId.High);

            // プロジェクトに TextureCubeAsset があれば、最初の 1 個を環境(HDRI)として結線する
            // (パス登録 → cook-on-resolve → preview.envasset。無ければランタイムの既定環境/devsky)。
            foreach (AssetRecord record in _registry.Enumerate())
            {
                if (record.TypeId == TextureCubeTypeId)
                {
                    _sync.EnsureAssetPathRegistered(record.AssetId);
                    _ = _channel.SendConsoleCommandAsync(
                        $"preview.envasset {sessionId:x} {record.AssetId.Low:x} {record.AssetId.High:x}");
                    break;
                }
            }
        }
    }
}
