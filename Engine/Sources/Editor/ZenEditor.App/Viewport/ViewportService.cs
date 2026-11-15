using System;
using System.Collections.Generic;
using System.IO;
using Avalonia.Threading;
using ZenEditor.Controls;
using ZenEditor.UI;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;
using ZenEditor.Terrain;

namespace ZenEditor.App.Viewport
{
    /// <summary>
    /// ビューポート（埋め込みランタイム）の起動/停止とランタイム操作(IPC)を仲介する。
    /// 実体の <see cref="NativeAppHost"/> は View が生成し、ViewportViewModel 経由で <see cref="Host"/> に登録される。
    /// メニュー(Viewport → Launch/Stop)からはこのサービス経由で制御する。
    /// </summary>
    public sealed class ViewportService : IRuntimeProcessProvider, ZenEditor.RuntimePreview.IRuntimeHost
    {
        private NativeAppHost? _host;

        /// <summary>
        /// 埋め込みネイティブ窓の上でクリックしても Avalonia のフォーカスは動かないため、
        /// ビューポート由来の操作(ピック等)の後に呼んでフォーカスを寄せる。これをしないと
        /// 文脈キー <c>focusedPanel</c> が直前のパネルのまま残り、そのパネル向けの割り当てが
        /// 勝って(実行できないまま)キーが握りつぶされる。
        /// </summary>
        public void FocusSurface()
        {
            for (Avalonia.Visual? v = _host; v != null; v = Avalonia.VisualTree.VisualExtensions.GetVisualParent(v))
            {
                if (v is Avalonia.Controls.Control { Focusable: true } control)
                {
                    control.Focus();
                    return;
                }
            }
        }

        public NativeAppHost? Host
        {
            get => _host;
            set
            {
                if (_host != null)
                {
                    _host.StateChanged -= RaiseStateChanged;
                    _host.Exited -= OnHostExited;
                }
                _host = value;
                if (_host != null)
                {
                    // アタッチ前に exe を設定しておくと、ビジュアルツリーへのアタッチ時に自動で埋め込みが始まる。
                    // WorkingDirectory はホスト側が exe のディレクトリへフォールバックするため設定不要。
                    _host.ExePath = ExePath;
                _host.Arguments = Arguments;
                    _host.StateChanged += RaiseStateChanged;
                    _host.Exited += OnHostExited;
                }
                RaiseStateChanged();
            }
        }

        /// <summary>ランタイム(埋め込みプロセス)が接続中か。</summary>
        public bool IsRunning => _host?.IsEmbedded ?? false;

        /// <summary>埋め込みランタイムの PID(未起動なら null)。VS デバッガアタッチ用。</summary>
        public int? RuntimeProcessId => _host?.ProcessId;

        /// <summary>接続状態が変化したとき。ホストのイベント由来のため非 UI スレッドから届き得る。</summary>
        public event System.Action? StateChanged;

        private void RaiseStateChanged() => StateChanged?.Invoke();

        /// <summary>埋め込みランタイム exe。composition root(App)が解決して設定する(見つからなければ空)。</summary>
        public string ExePath { get; set; } = string.Empty;

        /// <summary>ランタイムの起動引数(EditorGeneralConfig.RuntimeArguments。例: --attachPIX)。</summary>
        public string Arguments { get; set; } = string.Empty;

        /// <summary>ランタイム exe が解決済みで存在するか(プレースホルダの案内文の出し分け用)。</summary>
        public bool HasRuntimeExe => !string.IsNullOrEmpty(ExePath) && File.Exists(ExePath);

        /// <summary>
        /// ランタイム IPC(コンソールコマンド送信用)。起動時に App が設定する。
        /// </summary>
        public RuntimeChannel? Channel
        {
            get => _channel;
            set
            {
                _channel?.Off<ZenEditor.Generated.Cpp.PlacementPreviewTransformMsgReader>();
                _channel?.Off<ZenEditor.Generated.Cpp.SceneViewportReadyMsgReader>();
                _channel = value;
                _channel?.On<ZenEditor.Generated.Cpp.PlacementPreviewTransformMsgReader>(OnPlacementTransform);
                _channel?.On<ZenEditor.Generated.Cpp.SceneViewportReadyMsgReader>(OnSceneViewportReady);
            }
        }

        private RuntimeChannel? _channel;

        // ===== 配置プレビュー(ドラッグ中のゴースト表示+レイ配置。ランタイム側が実体)=====

        /// <summary>Guid → cooked パス登録(SceneSyncService)。App が設定する(プレビュー対象の解決用)。</summary>
        public System.Action<AssetId>? RegisterAssetPath { get; set; }

        /// <summary>ランタイムの配置プレビューが最後に返した交点(無効なら null)。ドロップ時に使う。</summary>
        public SpawnPlacement? LastPlacement { get; private set; }

        private bool _placementActive;

        /// <summary>
        /// ドラッグ中のカーソル位置(ビューポート正規化 [0,1])を配置プレビューへ送る。
        /// 初回はプレビュー開始(ゴースト生成)も送る。未接続なら何もしない。
        /// </summary>
        public void UpdatePlacementPreview(AssetId asset, AssetTypeId assetTypeId, double u, double v)
        {
            if (Channel is not { } channel)
            {
                return;
            }
            if (!_placementActive)
            {
                _placementActive = true;
                LastPlacement = null;
                // ランタイムが Guid からメッシュを解決できるよう、cooked パス(+依存)を先に登録する。
                RegisterAssetPath?.Invoke(asset);
                _ = channel.SendPlacementPreviewBeginAsync(asset, assetTypeId.Value); // IPC は wire u32
            }
            _ = channel.SendPlacementPreviewMoveAsync((float)u, (float)v);
        }

        /// <summary>配置プレビュー終了(ゴースト破棄)。LastPlacement はドロップ側が拾うまで保持する。</summary>
        public void EndPlacementPreview()
        {
            if (_placementActive)
            {
                _placementActive = false;
                _ = Channel?.SendPlacementPreviewEndAsync();
            }
        }

        // ソケット読みスレッドから届く。ドロップ(UI スレッド)は最後の値を読むだけなので配送は不要。
        private void OnPlacementTransform(ZenEditor.Generated.Cpp.PlacementPreviewTransformMsgReader transform) =>
            LastPlacement = transform.Valid != 0 ? new SpawnPlacement(transform.Translation) : null;

        /// <summary>PIX の GPU フレームキャプチャを要求する(ランタイムの gpu.capture コマンド。
        /// --attachPIX 起動時のみ有効。保存先は Saved/Captures)。未接続なら何もしない。</summary>
        public void CapturePixFrame()
        {
            _ = Channel?.SendConsoleCommandAsync("gpu.capture");
        }

        /// <summary>スクリーンショットを要求する(ランタイムの TakeScreenShot コマンド。原寸・UI 込みで Saved/ScreenShots へ。
        /// 完了はランタイムからの通知がトーストになる)。未接続なら何もしない。</summary>
        public void TakeScreenshot()
        {
            _ = Channel?.SendConsoleCommandAsync("TakeScreenShot");
        }

        /// <summary>
        /// メインビューポートの表示モード(per-view の viewport.viewmode = C++ ViewMode 値。
        /// バッファ可視化 Depth/SSAO/Hi-Z 等も同じ enum に統合済み)をランタイムへ送る。
        /// プレビュー窓/サムネイルには波及しない(それぞれ per-view 設定を持つ)。未接続なら何もしない。
        /// </summary>
        /// <summary>表示モード Terrain WorldData(38)で重ねる層スロット(viewport.terrainworlddata。10..13 = Paint0..3)。</summary>
        public void SetTerrainWorldDataView(int slot) =>
            _ = Channel?.SendConsoleCommandAsync($"viewport.terrainworlddata {System.Math.Clamp(slot, 0, 17)}");

        public void SetViewMode(int viewMode)
        {
            _ = Channel?.SendConsoleCommandAsync($"viewport.viewmode {viewMode}");
        }

        /// <summary>リファレンス・パストレーサ(viewport.pathtracer)の有効/無効をランタイムへ送る。未接続なら何もしない。</summary>
        public void SetPathTracerEnabled(bool enabled)
        {
            _ = Channel?.SendConsoleCommandAsync($"viewport.pathtracer {(enabled ? 1 : 0)}");
        }

        /// <summary>
        /// 床グリッドの表示状態。ランタイム側の真実は per-view 設定(RenderViewSettings.showGrid)だが、
        /// エディタ側の UI(メニューのチェック・ツールバー)が参照する複製をここに 1 つだけ持つ。
        /// ランタイムへは常に明示値(<c>viewport.grid 0|1</c>)を送るため、トグルの取りこぼしでずれない。
        /// </summary>
        public bool IsGridVisible { get; private set; } = true;

        /// <summary>グリッド表示が変わったとき(メニュー/ツールバーの表示同期用)。</summary>
        public event System.Action? GridVisibilityChanged;

        /// <summary>床グリッドの表示を設定してランタイムへ送る。未接続でも状態は保持し、接続時に再送する。</summary>
        public void SetGridVisible(bool visible)
        {
            if (IsGridVisible == visible)
            {
                return;
            }
            IsGridVisible = visible;
            PushGridVisible();
            GridVisibilityChanged?.Invoke();
        }

        /// <summary>床グリッドの表示を反転する(メニュー "Show Grid")。</summary>
        public void ToggleGrid() => SetGridVisible(!IsGridVisible);

        /// <summary>
        /// 保持している状態をそのままランタイムへ送る。設定の復元(起動時)と再接続時の再適用に使う
        /// (ランタイムは既定 ON で起動するため、OFF のまま再起動すると送り直さない限りずれる)。
        /// </summary>
        public void PushGridVisible()
        {
            _ = Channel?.SendConsoleCommandAsync($"viewport.grid {(IsGridVisible ? 1 : 0)}");
        }

        /// <summary>設定(PerUser)から復元した初期値を、イベントを起こさずに入れる。</summary>
        public void InitializeGridVisible(bool visible) => IsGridVisible = visible;

        /// <summary>
        /// メインビューポートの描画機能ショーフラグ(per-view。C++ RenderViewSettings.showFlags)。
        /// グリッドと同じ「UI 用の複製を 1 つ持ち、ランタイムへは常に明示値を送る」流儀。
        /// r.* の CVar とは AND なので、CVar でエンジン全体を切ってある機能はここを立てても出ない。
        /// </summary>
        public ViewportShowFlags ShowFlags { get; private set; } = ViewportShowFlags.Default;

        /// <summary>ショーフラグが変わったとき(メニューのチェック同期用)。</summary>
        public event System.Action? ShowFlagsChanged;

        /// <summary>フラグが立っているか。ポスト群の子は親 PostProcessing も要求する(C++ IsShown と同じ規則)。</summary>
        public bool IsShown(ViewportShowFlags flag)
        {
            const ViewportShowFlags postChildren =
                ViewportShowFlags.Bloom | ViewportShowFlags.DepthOfField | ViewportShowFlags.MotionBlur;
            if ((postChildren & flag) != 0 && (ShowFlags & ViewportShowFlags.PostProcessing) == 0)
            {
                return false;
            }
            return (ShowFlags & flag) != 0;
        }

        /// <summary>1 つのショーフラグを設定してランタイムへ送る(未接続でも保持し、接続時に再送)。</summary>
        public void SetShowFlag(ViewportShowFlags flag, bool shown)
        {
            ViewportShowFlags next = shown ? (ShowFlags | flag) : (ShowFlags & ~flag);
            if (next == ShowFlags)
            {
                return;
            }
            ShowFlags = next;
            PushShowFlag(flag);
            ShowFlagsChanged?.Invoke();
        }

        /// <summary>1 フラグ分だけ明示値で送る(名前は C++ 側 viewport.show の表と同じ)。</summary>
        private void PushShowFlag(ViewportShowFlags flag)
        {
            foreach (ViewportShowFlagInfo info in ViewportShowFlagCatalog.AllItems)
            {
                if (info.Flag == flag)
                {
                    _ = Channel?.SendConsoleCommandAsync(
                        $"viewport.show {info.ConsoleName} {((ShowFlags & flag) != 0 ? 1 : 0)}");
                    return;
                }
            }
        }

        /// <summary>
        /// 保持しているフラグを全量でランタイムへ再適用する(起動時の復元・再接続時)。
        /// ランタイムは既定 ON で起動するので、OFF のまま再接続すると送り直さない限りずれる。
        /// </summary>
        public void PushShowFlags()
        {
            foreach (ViewportShowFlagInfo info in ViewportShowFlagCatalog.AllItems)
            {
                _ = Channel?.SendConsoleCommandAsync(
                    $"viewport.show {info.ConsoleName} {((ShowFlags & info.Flag) != 0 ? 1 : 0)}");
            }
        }

        /// <summary>
        /// メッシュレットのオクルージョン判定の可視化(viewport.occlusiondebug。メインビューポートの view 設定)。
        /// ON = カリングせず judgement だけ記録し、MPH ▸ Meshlet ビューで「消される判定のクラスタ」を赤く塗る
        /// (見えているのに赤 = 過剰カリング)。グリッドと同じ UI 用複製で、常に明示値を送る。
        /// </summary>
        public bool IsOcclusionDebug { get; private set; }

        public event System.Action? OcclusionDebugChanged;

        public void SetOcclusionDebug(bool enabled)
        {
            if (IsOcclusionDebug == enabled)
            {
                return;
            }
            IsOcclusionDebug = enabled;
            PushOcclusionDebug();
            OcclusionDebugChanged?.Invoke();
        }

        /// <summary>保持している状態をそのままランタイムへ送る(再接続時の再適用)。</summary>
        public void PushOcclusionDebug()
        {
            _ = Channel?.SendConsoleCommandAsync($"viewport.occlusiondebug {(IsOcclusionDebug ? 1 : 0)}");
        }

        /// <summary>
        /// GI プローブのデバッグ球(viewport.giprobes。メインビューポートの view 設定)。ON = ベイク済みプローブ位置に
        /// SH で陰影づけした小球を描く(Build ▸ Build Lighting の結果確認)。グリッドと同じ UI 用複製で、
        /// 常に明示値を送る。既定 OFF(ランタイム側 CVar の既定と一致)。
        /// </summary>
        public bool IsGiProbesVisible { get; private set; }

        /// <summary>プローブ球の表示が変わったとき(ツールバー「表示 ▾」の同期用)。</summary>
        public event System.Action? GiProbesVisibilityChanged;

        /// <summary>プローブ球の表示を設定してランタイムへ送る。未接続でも状態は保持し、接続時に再送する。</summary>
        public void SetGiProbesVisible(bool visible)
        {
            if (IsGiProbesVisible == visible)
            {
                return;
            }
            IsGiProbesVisible = visible;
            PushGiProbesVisible();
            GiProbesVisibilityChanged?.Invoke();
        }

        /// <summary>保持している状態をそのままランタイムへ送る(再接続時の再適用)。</summary>
        public void PushGiProbesVisible()
        {
            _ = Channel?.SendConsoleCommandAsync($"viewport.giprobes {(IsGiProbesVisible ? 1 : 0)}");
        }

        /// <summary>
        /// エディタ開発アイコン(ライト/プローブ等のビルボード)の表示状態。ランタイム側の真実は
        /// per-view 設定(RenderViewSettings.showEditorIcons)で、ここはグリッドと同じ UI 用複製。
        /// ランタイムへは常に明示値(<c>viewport.icons 0|1</c>)を送るため、トグルの取りこぼしでずれない。
        /// </summary>
        public bool IsEditorIconsVisible { get; private set; } = true;

        /// <summary>開発アイコン表示が変わったとき(メニュー/ツールバーの表示同期用)。</summary>
        public event System.Action? EditorIconsVisibilityChanged;

        /// <summary>開発アイコンの表示を設定してランタイムへ送る。未接続でも状態は保持し、接続時に再送する。</summary>
        public void SetEditorIconsVisible(bool visible)
        {
            if (IsEditorIconsVisible == visible)
            {
                return;
            }
            IsEditorIconsVisible = visible;
            PushEditorIconsVisible();
            EditorIconsVisibilityChanged?.Invoke();
        }

        /// <summary>開発アイコンの表示を反転する(ビューポートの G キー転送/コマンドパレット)。</summary>
        public void ToggleEditorIcons() => SetEditorIconsVisible(!IsEditorIconsVisible);

        /// <summary>保持している状態をそのままランタイムへ送る(設定の復元と再接続時の再適用)。</summary>
        public void PushEditorIconsVisible()
        {
            _ = Channel?.SendConsoleCommandAsync($"viewport.icons {(IsEditorIconsVisible ? 1 : 0)}");
        }

        /// <summary>設定(PerUser)から復元した初期値を、イベントを起こさずに入れる。</summary>
        public void InitializeEditorIconsVisible(bool visible) => IsEditorIconsVisible = visible;

        // ===== シーンビューポートペイン(UE 型スプリッタ分割: 1 ペイン = 1 埋め込み窓)=====
        // メインペイン=既存の NativeAppHost(ランタイムのメイン窓)。追加 3 ペインはランタイムが
        // 生成する第 2 窓(SceneViewportSession)を ExternalHwndHost へ埋め込む(アセットプレビューと同型)。
        // ペインの per-view 設定の真実はエディタ側(このモデル)で、変更のたび宣言的全量を送る。

        /// <summary>追加ペイン 1 枚のモデル(sessionId 固定・HWND アタッチ状態・per-view 設定)。</summary>
        public sealed class SceneViewportPane
        {
            internal SceneViewportPane(ulong sessionId, int axisView, int viewMode)
            {
                SessionId = sessionId;
                AxisView = axisView;
                ViewModeValue = viewMode;
            }

            public ulong SessionId { get; }
            /// <summary>埋め込み先(ペイン View が生成して登録。未登録=非表示レイアウト)。</summary>
            public ExternalHwndHost? Host { get; internal set; }
            internal System.IntPtr PendingHwnd { get; set; } = System.IntPtr.Zero;
            internal bool OpenSent { get; set; }
            // per-view 設定(変更のたび全量送信=Ready 後の初期 push・再接続復元と同じ経路)。
            public int ViewModeValue { get; set; }
            public bool ShowGrid { get; set; } = true;
            public bool ShowEditorIcons { get; set; }
            public bool ShowViewAxes { get; set; } = true;
            /// <summary>軸固定ビュー(0=自由透視、1..6=Top/Bottom/Front/Back/Left/Right=正射影)。</summary>
            public int AxisView { get; set; }
            /// <summary>描画機能のショーフラグ(per-view。既定 = コリジョン以外 ON)。</summary>
            public ViewportShowFlags ShowFlags { get; set; } = ViewportShowFlags.Default;
        }

        /// <summary>追加ペイン(右上/左下/右下の 3 枚。sessionId=1..3 固定)。
        /// 既定は DCC の 4 面配置(右上=Top / 左下=Front / 右下=Right)+ワイヤーフレーム。</summary>
        public IReadOnlyList<SceneViewportPane> ScenePanes { get; } = new[]
        {
            new SceneViewportPane(1, axisView: 1, viewMode: 6), // 右上=Top
            new SceneViewportPane(2, axisView: 3, viewMode: 6), // 左下=Front
            new SceneViewportPane(3, axisView: 6, viewMode: 6), // 右下=Right
        };

        /// <summary>
        /// メインビューポートの 4 分割状態(エディタ側スプリッタレイアウト)。ON で追加ペイン窓を
        /// Open し、OFF で Close する(ランタイム側は窓プール保持=再 ON が速い)。
        /// </summary>
        public bool IsViewportSplit { get; private set; }

        /// <summary>4 分割状態が変わったとき(ツールバー/レイアウト/設定保存の同期用)。</summary>
        public event System.Action? ViewportSplitChanged;

        /// <summary>
        /// 最大化中のペイン(-1=なし(2x2)、0=メインペイン、1..3=追加ペインの sessionId)。
        /// 分割 ON のときだけ意味を持つ。最大化中は見えないペインの窓を閉じる(GPU を使わせない)。
        /// </summary>
        public int MaximizedPane { get; private set; } = -1;

        /// <summary>最大化ペインが変わったとき(レイアウト/ボタン表示の同期用)。</summary>
        public event System.Action? MaximizedPaneChanged;

        /// <summary>最大化ペインを設定する(-1=2x2 へ戻す)。分割 OFF 中は無視。</summary>
        public void SetMaximizedPane(int pane)
        {
            if (!IsViewportSplit || MaximizedPane == pane)
            {
                return;
            }
            MaximizedPane = pane;
            SyncPaneWindows();
            MaximizedPaneChanged?.Invoke();
        }

        /// <summary>最大化のトグル(同じペインをもう一度 = 2x2 へ戻す)。</summary>
        public void ToggleMaximizedPane(int pane) => SetMaximizedPane(MaximizedPane == pane ? -1 : pane);

        /// <summary>そのペインが現在のレイアウトで見えるか(分割/最大化の合成判定)。</summary>
        public bool IsPaneVisible(SceneViewportPane pane) =>
            IsViewportSplit && (MaximizedPane == -1 || MaximizedPane == (int)pane.SessionId);

        /// <summary>4 分割を設定する。ON=追加ペイン窓を開く / OFF=閉じる。未接続でも状態は保持する。</summary>
        public void SetViewportSplit(bool split)
        {
            if (IsViewportSplit == split)
            {
                return;
            }
            IsViewportSplit = split;
            if (MaximizedPane != -1)
            {
                MaximizedPane = -1; // 分割切替で最大化は解除(次の分割 ON は常に 2x2 から)
                MaximizedPaneChanged?.Invoke();
            }
            SyncPaneWindows();
            ViewportSplitChanged?.Invoke();
        }

        /// <summary>
        /// レイアウト状態(分割/最大化)に合わせてペイン窓の開閉を同期する。
        /// 見えるペイン=Open(未送信なら送る)/ 見えないペイン=Close(プール保持=再表示が速い)。
        /// </summary>
        private void SyncPaneWindows()
        {
            foreach (SceneViewportPane pane in ScenePanes)
            {
                if (IsPaneVisible(pane))
                {
                    TrySendOpenPane(pane);
                }
                else if (pane.OpenSent)
                {
                    _ = Channel?.SendCloseSceneViewportAsync(pane.SessionId);
                    pane.OpenSent = false;
                    pane.PendingHwnd = System.IntPtr.Zero;
                    if (System.OperatingSystem.IsWindows())
                    {
                        pane.Host?.DetachWindow();
                    }
                }
            }
        }

        /// <summary>4 分割を反転する(ツールバー)。</summary>
        public void ToggleViewportSplit() => SetViewportSplit(!IsViewportSplit);

        /// <summary>設定(PerUser)から復元した初期値を、イベントを起こさずに入れる(窓は開かない —
        /// 接続時の <see cref="ReopenScenePanes"/> が開く)。</summary>
        public void InitializeViewportSplit(bool split) => IsViewportSplit = split;

        /// <summary>
        /// ランタイム(再)接続時の再適用: 分割 ON ならペイン窓を開き直す(ランタイム再起動で窓は
        /// 消えているため OpenSent を破棄して再送する)。設定も Ready 後に全量 push される。
        /// </summary>
        public void ReopenScenePanes()
        {
            if (!IsViewportSplit)
            {
                return;
            }
            foreach (SceneViewportPane pane in ScenePanes)
            {
                pane.OpenSent = false;
                pane.PendingHwnd = System.IntPtr.Zero;
                TrySendOpenPane(pane);
            }
        }

        /// <summary>
        /// ペイン View の埋め込みホスト登録(コンテナ生成と Ready の競合は双方から TryAttach で解く
        /// — アセットプレビューと同じ順序契約)。
        /// </summary>
        public void AttachPaneHost(SceneViewportPane pane, ExternalHwndHost host)
        {
            pane.Host = host;
            host.HostCreated += () =>
            {
                TrySendOpenPane(pane);
                TryAttachPane(pane);
            };
            if (host.IsContainerReady)
            {
                TrySendOpenPane(pane);
                TryAttachPane(pane);
            }
        }

        /// <summary>ペインの per-view 設定を全量でランタイムへ送る(ツールバー変更・Ready 直後)。</summary>
        public void PushPaneSettings(SceneViewportPane pane)
        {
            _ = Channel?.SendSceneViewportSettingsAsync(pane.SessionId,
                (byte)pane.ViewModeValue, pane.ShowGrid, pane.ShowEditorIcons, pane.ShowViewAxes,
                (byte)pane.AxisView, (uint)pane.ShowFlags);
        }

        private void TrySendOpenPane(SceneViewportPane pane)
        {
            if (!IsPaneVisible(pane) || pane.OpenSent || !IsRunning || Channel is not { } channel
                || pane.Host is not { IsContainerReady: true })
            {
                return;
            }
            pane.OpenSent = true;
            _ = channel.SendOpenSceneViewportAsync(pane.SessionId);
            PushPaneSettings(pane); // Open → Settings の順(ランタイムの op キューが順序を保証)
        }

        // ソケット読みスレッドから届く → UI スレッドでアタッチ(ExternalHwndHost は UI スレッド専用)。
        private void OnSceneViewportReady(ZenEditor.Generated.Cpp.SceneViewportReadyMsgReader ready)
        {
            Dispatcher.UIThread.Post(() =>
            {
                foreach (SceneViewportPane pane in ScenePanes)
                {
                    if (pane.SessionId == ready.SessionId)
                    {
                        pane.PendingHwnd = new System.IntPtr(unchecked((long)ready.Hwnd));
                        TryAttachPane(pane);
                        break;
                    }
                }
            });
        }

        private static void TryAttachPane(SceneViewportPane pane)
        {
            if (System.OperatingSystem.IsWindows() && pane.PendingHwnd != System.IntPtr.Zero
                && pane.Host is { IsContainerReady: true } host)
            {
                host.AttachWindow(pane.PendingHwnd);
            }
        }

        /// <summary>
        /// ギズモ共有状態(GizmoStateMsg の双方向 LWW 同期)のエディタ側複製。
        /// 両側がローカルで即時変更でき(エディタ=メニュー/ツールバー、ランタイム=W/E/R/X キー)、
        /// 変更した側が全量を送る。ランタイム発の変更は <see cref="ApplyRemoteGizmoState"/> で入る
        /// (再送しない=エコー抑止)。Scale モードは空間設定に関わらず常に Local(ランタイム仕様)。
        /// </summary>
        public bool IsGizmoLocal { get; private set; }

        /// <summary>ギズモ操作モードの複製(0=Translate 1=Rotate 2=Scale 3=Select)。</summary>
        public byte GizmoMode { get; private set; }

        /// <summary>ギズモ軸空間が変わったとき(メニュー/ツールバー/設定保存の同期用。ローカル・リモート両方)。</summary>
        public event System.Action? GizmoSpaceChanged;

        /// <summary>ギズモ操作モードが変わったとき(ツールバー/設定保存の同期用。ローカル・リモート両方)。</summary>
        public event System.Action? GizmoModeChanged;

        /// <summary>ギズモ操作モードを設定してランタイムへ送る。未接続でも状態は保持し、接続時に再送する。</summary>
        public void SetGizmoMode(byte mode)
        {
            if (GizmoMode == mode)
            {
                return;
            }
            GizmoMode = mode;
            PushGizmoState();
            GizmoModeChanged?.Invoke();
        }

        /// <summary>ギズモ軸空間を設定してランタイムへ送る。未接続でも状態は保持し、接続時に再送する。</summary>
        public void SetGizmoLocal(bool local)
        {
            if (IsGizmoLocal == local)
            {
                return;
            }
            IsGizmoLocal = local;
            PushGizmoState();
            GizmoSpaceChanged?.Invoke();
        }

        /// <summary>ギズモ軸空間を反転する(メニュー / ツールバー)。</summary>
        public void ToggleGizmoSpace() => SetGizmoLocal(!IsGizmoLocal);

        /// <summary>ランタイム発の状態変更(Q/W/E/R/X キー等)を複製へ適用する。**再送しない**(エコー抑止)。</summary>
        public void ApplyRemoteGizmoState(byte mode, byte space)
        {
            if (GizmoMode != mode)
            {
                GizmoMode = mode;
                GizmoModeChanged?.Invoke(); // 設定保存と UI 追従(送信はしない)
            }
            bool local = space != 0;
            if (IsGizmoLocal != local)
            {
                IsGizmoLocal = local;
                GizmoSpaceChanged?.Invoke(); // 設定保存と UI 追従(送信はしない)
            }
        }

        // ---- カメラ速度段階(camera.speed 1..8)。ギズモ状態と同じ双方向 LWW(エディタ=スライダ、
        //      ランタイム=RMB+ホイール/コンソール)。エディタ → ランタイムは console command で明示値を送る ----

        public const int CameraSpeedMin = 1;
        public const int CameraSpeedMax = 8;

        /// <summary>カメラ速度段階の複製(1..8。4 = 4 m/s、1 段で 2 倍)。</summary>
        public int CameraSpeed { get; private set; } = 4;

        /// <summary>カメラ速度段階が変わったとき(ツールバー/設定保存の同期用。ローカル・リモート両方)。</summary>
        public event System.Action? CameraSpeedChanged;

        /// <summary>カメラ速度段階を設定してランタイムへ送る(範囲外はクランプ)。未接続でも状態は保持し、接続時に再送する。</summary>
        public void SetCameraSpeed(int level)
        {
            level = System.Math.Clamp(level, CameraSpeedMin, CameraSpeedMax);
            if (CameraSpeed == level)
            {
                return;
            }
            CameraSpeed = level;
            PushCameraSpeed();
            CameraSpeedChanged?.Invoke();
        }

        /// <summary>ランタイム発の変更(RMB+ホイール等)を複製へ適用する。**再送しない**(エコー抑止)。</summary>
        public void ApplyRemoteCameraSpeed(int level)
        {
            level = System.Math.Clamp(level, CameraSpeedMin, CameraSpeedMax);
            if (CameraSpeed == level)
            {
                return;
            }
            CameraSpeed = level;
            CameraSpeedChanged?.Invoke(); // 設定保存と UI 追従(送信はしない)
        }

        /// <summary>保持している値を明示値でランタイムへ送る(起動時の復元と再接続時の再適用)。</summary>
        public void PushCameraSpeed()
        {
            _ = Channel?.SendConsoleCommandAsync($"camera.speed {CameraSpeed}");
        }

        /// <summary>設定(PerUser)から復元した初期値を、イベントを起こさずに入れる(範囲外はクランプ)。</summary>
        public void InitializeCameraSpeed(int level) =>
            CameraSpeed = System.Math.Clamp(level, CameraSpeedMin, CameraSpeedMax);

        // ---- 地形ブラシ(ProceduralLandscape.md §3.3 L1-c / §8.2)。状態の真実はここ。変更のたび全量を送る ----

        /// <summary>
        /// 地形ブラシの宣言的状態(ランタイムへ全量送る)。LayerId = 書き込み先の編集層(TerrainEditLayer.Id。空 = なし)。
        /// CanWrite/HeightAlpha/HeightUnit はその層から TerrainEditContribution が写す(ランタイムはセッションをこれに束縛する)。
        /// </summary>
        /// <summary>
        /// 地形ブラシの宣言的状態(ランタイムへ全量送る)。Target = 0 は高さ(Paint 層を GPU で彫る)、1..4 = WorldData Paint0..3
        /// (ランタイムがスタンプを返し、エディタが CPU で塗る = ProceduralLandscape.md §13.5)。
        /// </summary>
        /// <summary>
        /// 地形ブラシの宣言的状態(ランタイムへ全量送る)。§13.13 の選択肢: Falloff = <see cref="TerrainBrushFalloff"/>、Buildup = 蓄積上限(m。0 = 無制限)、
        /// Shape = <see cref="TerrainBrushShape"/>、MaskTexture = マスクのテクスチャアセット(画素から作ったマスクは <see cref="TerrainBrushMask"/>)、MaskRotation = 度、
        /// PatternScale = m、PaintRestore = Field の手描きの「修正を消す」(強さを下げて下の結果に戻す。TerrainFields.md §3.3)、PaintBuildup = 塗りの蓄積上限(0..1。0 = 無制限)。
        /// </summary>
        public sealed record TerrainBrushState(
            bool Enabled, byte Mode, AssetId LayerId, bool CanWrite, float Radius, float Hardness, float Strength,
            float TargetHeight, float HeightAlpha, float HeightUnit, bool FlattenFromStart = true, byte Target = 0, bool PenPressure = true,
            bool LiveSession = false, int PaintValue = 255,
            TerrainBrushFalloff Falloff = TerrainBrushFalloff.Smooth, float Buildup = 0.0f, TerrainBrushShape Shape = TerrainBrushShape.Circle,
            AssetId MaskTexture = default, float MaskRotation = 0.0f, float PatternScale = 16.0f,
            bool PaintRestore = false, float PaintBuildup = 0.0f, bool Invert = false);

        /// <summary>ブラシのマスク画像(復号済み u8。形が Alpha/Pattern のとき CPU ペイントとランタイムが使う)。null = 無し。</summary>
        public TerrainBrushMaskImage? TerrainBrushMask { get; private set; }

        /// <summary>マスク画像を差し替えてランタイムへ送る(null = 消す)。</summary>
        public void SetTerrainBrushMask(TerrainBrushMaskImage? mask)
        {
            TerrainBrushMask = mask;
            PushTerrainBrushMask();
        }

        private void PushTerrainBrushMask()
        {
            TerrainBrushMaskImage? mask = TerrainBrushMask;
            _ = Channel?.SendTerrainBrushMaskAsync(mask?.Width ?? 0, mask?.Height ?? 0, mask?.Data ?? System.Array.Empty<byte>());
        }

        public TerrainBrushState TerrainBrush { get; private set; } =
            new(false, 0, AssetId.Empty, false, 8.0f, 0.5f, 0.5f, 0.0f, 1.0f, 0.01f);

        /// <summary>編集中のレイヤーの表示(Terrain パネル)。Text = レイヤー名または描けない理由、CanAddLayer = Paint レイヤーが無い。</summary>
        public sealed record TerrainBrushTargetInfo(string Text, bool CanWrite, bool CanAddLayer);

        public TerrainBrushTargetInfo TerrainBrushTarget { get; private set; } = new("地形なし", false, false);

        /// <summary>書き込み先の表示が変わったとき。</summary>
        public event System.Action? TerrainBrushTargetChanged;

        public void SetTerrainBrushTarget(TerrainBrushTargetInfo info)
        {
            if (TerrainBrushTarget == info)
            {
                return;
            }
            TerrainBrushTarget = info;
            TerrainBrushTargetChanged?.Invoke();
        }


        /// <summary>地形ブラシの状態が変わったとき(ツールバー追従)。</summary>
        public event System.Action? TerrainBrushChanged;

        /// <summary>地形ブラシの状態を差し替えてランタイムへ送る。</summary>
        public void SetTerrainBrush(TerrainBrushState state)
        {
            if (TerrainBrush == state)
            {
                return;
            }
            TerrainBrush = state;
            PushTerrainBrush();
            TerrainBrushChanged?.Invoke();
        }

        public void SetTerrainBrushEnabled(bool enabled) => SetTerrainBrush(TerrainBrush with { Enabled = enabled });

        /// <summary>
        /// ブラシが OFF でもランタイムに編集セッションを張らせる(セクタ差分ライブ反映 §13.10 の宛先)。
        /// 地形をアタッチしている間 true。
        /// </summary>
        public void SetTerrainLiveSession(bool liveSession) => SetTerrainBrush(TerrainBrush with { LiveSession = liveSession });

        /// <summary>保持している地形ブラシ状態を全量で送る(再接続時)。</summary>
        public void PushTerrainBrush()
        {
            TerrainBrushState b = TerrainBrush;
            _ = Channel?.SendTerrainBrushToolAsync(b.Enabled, b.Mode, b.CanWrite, b.LayerId, b.Radius, b.Hardness, b.Strength,
                b.TargetHeight, b.HeightAlpha, b.HeightUnit, b.FlattenFromStart, b.Target, b.PenPressure, b.LiveSession,
                (byte)b.Falloff, b.Buildup, (byte)b.Shape, b.MaskRotation * (MathF.PI / 180.0f), b.PatternScale, b.Invert);
            if (TerrainBrushMask != null)
            {
                PushTerrainBrushMask(); // 再接続でもマスクを持たせる
            }
        }

        /// <summary>WorldData の u8 層 1 ノードぶんをランタイムの表示へ写す(WorldData ペイント。§13.5)。</summary>
        public void UploadTerrainWorldData(AssetId terrainId, uint slot, uint lod, uint gridX, uint gridZ, byte[] data)
        {
            TerrainWorldDataUploaded?.Invoke(terrainId, slot, lod, gridX, gridZ);
            _ = Channel?.SendTerrainWorldDataUploadAsync(terrainId, slot, lod, gridX, gridZ, data);
        }

        /// <summary>テスト用: 送った WorldData 上書きの記録(null = 記録しない)。</summary>
        internal System.Action<AssetId, uint, uint, uint, uint>? TerrainWorldDataUploaded { get; set; }

        /// <summary>
        /// 地形 Paint 層のセクタ差分をランタイムへ上書き送信する(Undo/Redo・復元)。sessionId = 直近の編集セッション開始通知の値
        /// (前のセッション宛ての上書きはランタイムが捨てる)。
        /// </summary>
        public void UploadTerrainDelta(uint sessionId, AssetId layerId, uint sectorX, uint sectorZ, byte[] delta, bool initial = false) =>
            _ = Channel?.SendTerrainEditUploadDeltaAsync(sessionId, layerId, sectorX, sectorZ, delta, initial);

        /// <summary>
        /// セッション外の層の変化(α·u·(後 − 前)、m・257²)をランタイムの base へ足す(ProceduralLandscape.md §8.2 (e))。
        /// </summary>
        public void AdjustTerrainBase(uint sessionId, uint sectorX, uint sectorZ, float[] offsets)
        {
            TerrainBaseAdjustSent?.Invoke(sessionId, sectorX, sectorZ, offsets);
            _ = Channel?.SendTerrainEditBaseAdjustAsync(sessionId, sectorX, sectorZ, offsets);
        }

        /// <summary>テスト用: 送った base 補正の記録(null = 記録しない)。</summary>
        internal System.Action<uint, uint, uint, float[]>? TerrainBaseAdjustSent { get; set; }

        /// <summary>
        /// 侵食ベイクを開始する(ランタイムが World 内の地形を GPU で侵食し、結果をエディタの Procedural 層 "Erosion" へ返す)。
        /// 既定 = 液滴 200k・熱侵食 8 反復・差分 1 cm 単位。
        /// </summary>
        public void BakeTerrainErosion(uint seed = 1, uint dropletCount = 200000, uint thermalIterations = 8) =>
            _ = Channel?.SendTerrainErosionBakeAsync(seed, dropletCount, thermalIterations, 0.01f);

        /// <summary>侵食ベイクを全パラメータ指定で開始する(Terrain パネルの「生成・ベイク」)。</summary>
        public void BakeTerrainErosion(TerrainErosionBakeOptions options)
        {
            TerrainErosionBakeSent?.Invoke(options);
            _ = Channel?.SendTerrainErosionBakeAsync(options);
        }

        /// <summary>テスト用: 送った侵食ベイクの記録(null = 記録しない)。</summary>
        internal System.Action<TerrainErosionBakeOptions>? TerrainErosionBakeSent { get; set; }

        /// <summary>保持している状態を全量でランタイムへ送る(起動時の復元と再接続時の再適用)。</summary>
        public void PushGizmoState()
        {
            _ = Channel?.SendGizmoStateAsync(GizmoMode, (byte)(IsGizmoLocal ? 1 : 0));
        }

        /// <summary>設定(PerUser)から復元した初期値を、イベントを起こさずに入れる。</summary>
        public void InitializeGizmoLocal(bool local) => IsGizmoLocal = local;

        /// <summary>設定(PerUser)から復元した初期値を、イベントを起こさずに入れる。</summary>
        public void InitializeGizmoMode(byte mode) => GizmoMode = mode;

        public void Start()
        {
            if (Host != null)
            {
                Host.ExePath = ExePath;
            Host.Arguments = Arguments;
                Host.IsVisible = true; // 一度終了して隠している場合に再表示してアタッチさせる
                Host.Restart();
            }
        }

        public void Stop()
        {
            if (Host != null)
            {
                Host.Stop();
                Host.IsVisible = false; // ネイティブ窓を外してドック可能に戻す
            }
        }

        // ランタイムが自分から終了したら、ネイティブウィンドウを外して Viewport を純 Avalonia 化する
        // (ネイティブ窓が乗っていると Dock のドロップ先を塞いで再ドックできなくなるため)。
        private void OnHostExited() => Dispatcher.UIThread.Post(() =>
        {
            if (_host != null)
            {
                _host.IsVisible = false;
            }
            RaiseStateChanged();
        });
    }
}
