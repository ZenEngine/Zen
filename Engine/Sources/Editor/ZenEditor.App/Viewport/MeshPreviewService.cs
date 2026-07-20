using System;
using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Sync;
using ZenEditor.Controls;
using ZenEditor.Ipc;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// アセット(StaticMesh)プレビューの司令塔。ダブルクリック(provider)からの要求を受け、
    ///  1. タブ表示(ActivateTab=合成ルートが MainWindowViewModel.ActivateMeshPreviewTab へ配線)
    ///  2. ランタイム未起動なら起動し、接続確立時に保留要求を送る(PlayModeService と同じ形)
    ///  3. アセットパス登録(SceneSyncService の既存キュー=依存優先・dedupe・非同期 cook を再利用)
    ///  4. 型付き OpenMeshPreview 送信 → MeshPreviewWindowReady(sessionId 一致のみ)で第 2 窓 HWND を
    ///     <see cref="ExternalHwndHost"/> へ埋め込み
    /// タブ非表示/クローズ(ホスト破棄)では CloseMeshPreview を送ってランタイム側の窓を隠し、
    /// タブ再表示(ホスト再生成)で最後のアセットを自動で開き直す。
    ///
    /// ID 契約: sessionId は Open 系列ごとに採番(ランタイム再起動中の古い Ready を破棄)、
    /// requestId は単調増加(ランタイムが最新以外のロード完了=FocusOn を破棄)。
    /// </summary>
    public sealed class MeshPreviewService
    {
        private readonly RuntimeChannel _channel;
        private readonly ViewportService _viewport;
        private readonly SceneSyncService _sync;

        private ExternalHwndHost? _host;
        private AssetId _lastAsset;
        private ulong _currentSessionId;
        private ulong _requestCounter;
        private bool _openPending; // ランタイム接続待ちの保留(接続確立時に消費)

        /// <summary>タブの表示/アクティブ化(合成ルートが配線)。</summary>
        public Action? ActivateTab { get; set; }

        public MeshPreviewService(RuntimeChannel channel, ViewportService viewport, SceneSyncService sync)
        {
            _channel = channel;
            _viewport = viewport;
            _sync = sync;
            _channel.RuntimeConnected += () =>
            {
                if (_openPending)
                {
                    _openPending = false;
                    Dispatcher.UIThread.Post(() => SendOpen(_lastAsset));
                }
            };
            _channel.MeshPreviewReadyReceived += (sessionId, hwnd) => Dispatcher.UIThread.Post(() =>
            {
                // sessionId 不一致=古いランタイム/古い要求の Ready(再起動中など)。掴まずに破棄する。
                if (sessionId != _currentSessionId || _host == null || hwnd == 0)
                {
                    return;
                }
                if (OperatingSystem.IsWindows())
                {
                    _host.AttachWindow(new IntPtr(unchecked((long)hwnd)));
                }
            });
        }

        /// <summary>プレビュータブのホスト(ビューが接続)。破棄/再生成に追従する。</summary>
        public ExternalHwndHost? Host
        {
            get => _host;
            set
            {
                if (_host == value)
                {
                    return;
                }
                _host = value;
                if (_host == null)
                {
                    return;
                }
                // タブ非表示/クローズ → ランタイム側の窓も隠す(隠れ swapchain へ描画させない)。
                _host.HostDestroyed += () =>
                {
                    _ = _channel.SendCloseMeshPreviewAsync(_currentSessionId);
                };
                // タブ再表示 → 最後のアセットを開き直す(Ready が再embedを運ぶ)。
                _host.HostCreated += () =>
                {
                    if (_lastAsset.IsValid)
                    {
                        Open(_lastAsset);
                    }
                };
            }
        }

        /// <summary>StaticMesh をプレビューする(ダブルクリックの入口。UI スレッド)。</summary>
        public void Open(AssetId assetId)
        {
            if (!assetId.IsValid)
            {
                return;
            }
            _lastAsset = assetId;
            ActivateTab?.Invoke();

            if (!_viewport.IsRunning)
            {
                _openPending = true;
                _viewport.Start(); // 接続確立時(RuntimeConnected)に保留分が送られる
                return;
            }
            SendOpen(assetId);
        }

        private void SendOpen(AssetId assetId)
        {
            if (!assetId.IsValid)
            {
                return;
            }
            // cooked パス+依存(メッシュヘッダ ImportMap のマテリアル等)の登録。既存の deps-first/
            // dedupe/非同期 cook キューが再帰的に面倒を見る。登録が Open より遅れて届いても
            // ランタイム側が再試行(Prefetch リトライ)して拾う。
            _sync.EnsureAssetPathRegistered(assetId);

            _currentSessionId++;
            ulong requestId = ++_requestCounter;
            _ = _channel.SendOpenMeshPreviewAsync(_currentSessionId, requestId, assetId.Low, assetId.High);
        }
    }
}
