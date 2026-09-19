using System;
using System.Collections.Generic;
using Avalonia.Threading;
using ZenEditor.UI;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.Ipc;

namespace ZenEditor.RuntimePreview
{
    /// <summary>
    /// ランタイムプロセスの起動状態(プレビューはランタイムが生きていないと開けない)。
    /// 実装はランタイム埋め込みの所有者(App の ViewportService)が DI 登録する。
    /// </summary>
    public interface IRuntimeHost
    {
        bool IsRunning { get; }
        void Start();
    }

    /// <summary>
    /// プレビュー窓シェル(所有者側の窓の抽象)。サービスは Avalonia の Window 型を知らない。
    /// 自前窓(StaticMesh ビューア)も外部窓への埋め込み(Prefab エディタ)も同じ契約に乗る。
    /// </summary>
    public interface IPreviewWindowShell
    {
        ulong SessionId { get; }

        /// <summary>ランタイム第 2 窓の埋め込み先コンテナ(null = まだ View 未構築)。</summary>
        ExternalHwndHost? Host { get; }

        void Activate();
        void Close();
        event Action? Closed;
    }

    /// <summary>
    /// アセットプレビューの司令塔(**複数窓対応**・アセット型非依存)。1 アセット = 1 セッションを
    /// sessionId で採番し、各セッションはランタイムの第 2 窓(PreviewViewportSession)に対応する。
    /// どのアセットを何のコントローラで表示するかは wire の assetType(fourCC)でランタイムが振り分ける
    /// (0 = StaticMesh 既定・'PRFB' = Prefab。Material 等の追加もこの層は無改造)。
    ///  - Open(asset, type): 自前窓(WindowFactory)。既に開いている同アセットの窓があれば前面化
    ///  - OpenEmbedded(asset, type, shell): 既存窓(アセットエディタ)への埋め込み。窓は呼び出し側所有
    ///  - **埋め込みの順序契約**: ランタイムの第 2 窓 HWND は MeshPreviewReady(sessionId) で届くが、
    ///    エディタ側コンテナ(ExternalHwndHost)の生成は非同期。どちらが先でも埋め込めるよう
    ///    「hwnd を保留 → コンテナ準備完了(HostCreated)or Ready 受信の遅い方で AttachWindow」する。
    ///  - 窓クローズ(shell.Closed)→ CloseMeshPreview(sessionId)(ランタイムは窓をプールへ返す)
    /// </summary>
    public sealed class AssetPreviewService
    {
        private static readonly AssetTypeId TextureCubeTypeId = AssetTypeId.Hash("Zen.TextureCube"); // 'TEXC'(TextureCubeAsset)

        private readonly RuntimeChannel _channel;
        private readonly IRuntimeHost _runtime;
        private readonly SceneSyncService _sync;
        private readonly IAssetRegistry _registry;
        private readonly ILogService _log;      // 開けない理由を Output Log へ(無言の early-return を残さない)

        private sealed class Session
        {
            public required ulong SessionId { get; init; }
            public required IPreviewWindowShell Shell { get; init; }
            public AssetId Asset { get; set; }
            public AssetTypeId AssetType { get; set; } // 既定(None)= StaticMesh 扱い
            public IntPtr PendingHwnd { get; set; }   // ランタイムから届いた埋め込み対象(コンテナ準備待ち)
            public bool OpenSent { get; set; }        // Open 送信済み(重複送信の抑止)
        }

        private readonly Dictionary<ulong, Session> _sessions = new();
        private readonly Dictionary<AssetId, ulong> _byAsset = new(); // Open(自前窓)の dedupe のみ
        private ulong _sessionCounter;
        private ulong _requestCounter;

        /// <summary>
        /// 自前窓の生成(合成ルートが Views を結ぶ)。(sessionId, assetId, assetTypeId) → 表示済みシェル。
        /// assetTypeId は wire の fourCC(0 = StaticMesh 既定)— 合成ルートはこれで View/VM を切り替える
        /// (Mesh 系 = 編集ビューア / 'SKEL'・'ANIM' = read-only のアニメーションプレビュー等)。
        /// アセット固有の VM/詳細パネルはこの factory の内側で完結する(サービスは知らない)。
        /// </summary>
        public Func<ulong, AssetId, AssetTypeId, IPreviewWindowShell>? WindowFactory { get; set; }

        /// <summary>
        /// セッションの Open をランタイムへ送信した直後(UI スレッド)。追加のコンテキストを Open の
        /// **後**に送りたい窓(アニメプレビューの SetAnimPreviewContext 等)がこれを契機にする —
        /// Open 前に送るとランタイム側で宛先セッション未生成のまま破棄される。
        /// </summary>
        public event Action<ulong>? SessionOpenSent;

        /// <summary>
        /// 環境(HDRI)に使う TextureCube アセットの id を返す(合成ルートがユーザー設定
        /// PreviewEnvironmentSettings.CubeAsset を結ぶ)。無効 id / 未登録 = 従来どおり
        /// プロジェクト最初の TextureCube(無ければランタイムの同梱既定環境)。
        /// </summary>
        public Func<AssetId>? EnvironmentCubeProvider { get; set; }

        public AssetPreviewService(RuntimeChannel channel, IRuntimeHost runtime, SceneSyncService sync,
            IAssetRegistry registry, ILogService log)
        {
            _channel = channel;
            _runtime = runtime;
            _sync = sync;
            _registry = registry;
            _log = log;

            // ランタイム(再)接続時: コンテナ準備済みでまだ Open 未送信のセッションへ送る。
            _channel.RuntimeConnected += () => Dispatcher.UIThread.Post(() =>
            {
                foreach (Session session in _sessions.Values)
                {
                    TrySendOpen(session);
                }
            });

            _channel.On<ZenEditor.Generated.Cpp.MeshPreviewReadyMsgReader>(ready => Dispatcher.UIThread.Post(() =>
            {
                ulong sessionId = ready.SessionId;
                ulong hwnd = ready.Hwnd;
                if (hwnd == 0 || !_sessions.TryGetValue(sessionId, out Session? session))
                {
                    return; // 未知/破棄済みセッション(閉じた窓の遅延 Ready)は破棄
                }
                session.PendingHwnd = new IntPtr(unchecked((long)hwnd));
                TryAttach(session); // コンテナが未生成なら HostCreated 時に再試行される
            }));
        }

        /// <summary>アセットを自前窓でプレビューする(ダブルクリックの入口。UI スレッド)。</summary>
        public void Open(AssetId assetId, AssetTypeId assetTypeId = default)
        {
            // 無言で何も起きない状態を作らない: 開けない理由は必ず Output Log へ出す。
            if (!assetId.IsValid)
            {
                _log.Log(LogLevel.Warning,
                    "アセットプレビューを開けません: AssetId が無効です(スキャン未完了/ヘッダ未読の可能性)", "AssetPreview");
                return;
            }
            if (WindowFactory == null)
            {
                _log.Log(LogLevel.Error, "アセットプレビューを開けません: WindowFactory 未設定(合成ルートの配線漏れ)", "AssetPreview");
                return;
            }

            // 既に同じアセットの窓が開いていれば前面化(UE 流。窓を増やさない)。
            if (_byAsset.TryGetValue(assetId, out ulong existing) && _sessions.TryGetValue(existing, out Session? open))
            {
                open.Shell.Activate();
                return;
            }

            ulong sessionId = ++_sessionCounter;
            IPreviewWindowShell shell;
            try
            {
                shell = WindowFactory(sessionId, assetId, assetTypeId);
            }
            catch (Exception e)
            {
                // 窓の構築が失敗すると「ダブルクリックしても何も出ない」になる。原因を必ず可視化する。
                _log.Log(LogLevel.Error, $"アセットプレビュー窓の生成に失敗しました: {e}", "AssetPreview");
                return;
            }
            Register(new Session
            {
                SessionId = sessionId,
                Shell = shell,
                Asset = assetId,
                AssetType = assetTypeId,
            });
            _byAsset[assetId] = sessionId;

            // 新規窓も明示的に前面化する(dedup パスと同じ)。埋め込みビューポートがフォアグラウンドを
            // 持っている状況では Show だけだと背面に開くことがある。
            shell.Activate();
        }

        /// <summary>
        /// 既存の窓(アセットエディタ)のコンテナへプレビューセッションを埋め込む(Prefab エディタ等)。
        /// Open(自前窓)との違いは「窓を作らない」だけで、以後の経路は共通。
        /// 同一アセットの重複判定は呼び出し側の責務(常に新セッションを割り当てる)。
        /// </summary>
        public ulong OpenEmbedded(AssetId assetId, AssetTypeId assetTypeId, IPreviewWindowShell shell)
        {
            ulong sessionId = ++_sessionCounter;
            Register(new Session
            {
                SessionId = sessionId,
                Shell = shell,
                Asset = assetId,
                AssetType = assetTypeId,
            });
            return sessionId;
        }

        /// <summary>両入口の共通後段: 登録・クローズ購読・ランタイム起動・コンテナ契機の結線。</summary>
        private void Register(Session session)
        {
            _sessions[session.SessionId] = session;
            session.Shell.Closed += () => Dispatcher.UIThread.Post(() => OnSessionClosed(session.SessionId));

            // ランタイムを先に起こす(窓/コンテナの初期化と並行)。
            if (!_runtime.IsRunning)
            {
                _runtime.Start();
            }

            // コンテナ準備完了で Open 送信 + 保留 hwnd の埋め込み。既に準備済みなら即座に。
            if (session.Shell.Host is { } host)
            {
                host.HostCreated += () => Dispatcher.UIThread.Post(() =>
                {
                    TrySendOpen(session);
                    TryAttach(session);
                });
                if (host.IsContainerReady)
                {
                    TrySendOpen(session);
                    TryAttach(session);
                }
            }
        }

        private void TrySendOpen(Session session)
        {
            if (session.OpenSent || session.Shell.Host is not { IsContainerReady: true } || !_runtime.IsRunning)
            {
                return; // コンテナ or ランタイム未準備。準備が整った側の契機で再入する
            }
            session.OpenSent = true;
            SendOpen(session.SessionId, session.Asset, session.AssetType);
            SessionOpenSent?.Invoke(session.SessionId);
        }

        private static void TryAttach(Session session)
        {
            if (session.PendingHwnd != IntPtr.Zero && session.Shell.Host is { IsContainerReady: true } host
                && OperatingSystem.IsWindows())
            {
                host.AttachWindow(session.PendingHwnd); // 冪等(既に同じ HWND なら no-op)
            }
        }

        private void OnSessionClosed(ulong sessionId)
        {
            if (!_sessions.TryGetValue(sessionId, out Session? session))
            {
                return;
            }
            _ = _channel.SendCloseMeshPreviewAsync(sessionId); // ランタイムは窓をプールへ返す
            _sessions.Remove(sessionId);
            if (_byAsset.TryGetValue(session.Asset, out ulong owner) && owner == sessionId)
            {
                _byAsset.Remove(session.Asset);
            }
        }

        private void SendOpen(ulong sessionId, AssetId assetId, AssetTypeId assetType)
        {
            // cooked パス+依存(メッシュヘッダ ImportMap のマテリアル等)の登録。既存の deps-first/
            // dedupe/非同期 cook キューが再帰的に面倒を見る。登録が Open より遅れて届いても
            // ランタイム側(ResourceManager)が登録時の自動再キューで拾う。
            _sync.EnsureAssetPathRegistered(assetId);

            ulong requestId = ++_requestCounter;
            // IPC メッセージは wire の u32(C++ 側 EditorLinkMessages と対)。
            _ = _channel.SendOpenMeshPreviewAsync(sessionId, requestId, assetId, assetType.Value);

            // 環境(HDRI): ユーザー設定のキューブ(パス指定)があればそれを、無ければプロジェクト最初の
            // TextureCubeAsset を結線する(パス登録 → cook-on-resolve → preview.envasset。どちらも無ければ
            // ランタイムの同梱既定環境)。
            AssetRecord? cube = null;
            AssetId preferredId = EnvironmentCubeProvider?.Invoke() ?? default;
            if (preferredId.IsValid
                && _registry.TryGetAsset(preferredId, out AssetRecord preferred)
                && preferred.TypeId == TextureCubeTypeId)
            {
                cube = preferred;
            }
            else
            {
                if (preferredId.IsValid)
                {
                    _log.Log(LogLevel.Warning, $"環境キューブ {preferredId} が見つからない/TextureCube でないため既定環境を使います", "AssetPreview");
                }
                foreach (AssetRecord record in _registry.Enumerate())
                {
                    if (record.TypeId == TextureCubeTypeId)
                    {
                        cube = record;
                        break;
                    }
                }
            }
            if (cube is { } env)
            {
                _sync.EnsureAssetPathRegistered(env.AssetId);
                _ = _channel.SendConsoleCommandAsync(
                    $"preview.envasset {sessionId:x} {env.AssetId.Low:x} {env.AssetId.High:x}");
            }
        }
    }
}
