using System.IO;
using Avalonia.Threading;
using ZenEditor.Controls;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;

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
                _channel = value;
                _channel?.On<ZenEditor.Generated.Cpp.PlacementPreviewTransformMsgReader>(OnPlacementTransform);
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
        public void UpdatePlacementPreview(AssetId asset, uint assetTypeId, double u, double v)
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
                _ = channel.SendPlacementPreviewBeginAsync(asset, assetTypeId);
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

        /// <summary>
        /// メインビューポートの表示モード(per-view の viewport.viewmode = C++ ViewMode 値。
        /// バッファ可視化 Depth/SSAO/Hi-Z 等も同じ enum に統合済み)をランタイムへ送る。
        /// プレビュー窓/サムネイルには波及しない(それぞれ per-view 設定を持つ)。未接続なら何もしない。
        /// </summary>
        public void SetViewMode(int viewMode)
        {
            _ = Channel?.SendConsoleCommandAsync($"viewport.viewmode {viewMode}");
        }

        /// <summary>リファレンス・パストレーサ(r.PathTracer)の有効/無効をランタイムへ送る。未接続なら何もしない。</summary>
        public void SetPathTracerEnabled(bool enabled)
        {
            _ = Channel?.SendConsoleCommandAsync($"r.PathTracer {(enabled ? 1 : 0)}");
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

        /// <summary>
        /// ギズモ共有状態(GizmoStateMsg の双方向 LWW 同期)のエディタ側複製。
        /// 両側がローカルで即時変更でき(エディタ=メニュー/ツールバー、ランタイム=W/E/R/X キー)、
        /// 変更した側が全量を送る。ランタイム発の変更は <see cref="ApplyRemoteGizmoState"/> で入る
        /// (再送しない=エコー抑止)。Scale モードは空間設定に関わらず常に Local(ランタイム仕様)。
        /// </summary>
        public bool IsGizmoLocal { get; private set; }

        /// <summary>ギズモ操作モードの複製(0=Translate 1=Rotate 2=Scale。現状 UI は無し・送信時の全量用)。</summary>
        public byte GizmoMode { get; private set; }

        /// <summary>ギズモ軸空間が変わったとき(メニュー/ツールバー/設定保存の同期用。ローカル・リモート両方)。</summary>
        public event System.Action? GizmoSpaceChanged;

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

        /// <summary>ランタイム発の状態変更(W/E/R/X キー等)を複製へ適用する。**再送しない**(エコー抑止)。</summary>
        public void ApplyRemoteGizmoState(byte mode, byte space)
        {
            GizmoMode = mode;
            bool local = space != 0;
            if (IsGizmoLocal != local)
            {
                IsGizmoLocal = local;
                GizmoSpaceChanged?.Invoke(); // 設定保存と UI 追従(送信はしない)
            }
        }

        /// <summary>保持している状態を全量でランタイムへ送る(起動時の復元と再接続時の再適用)。</summary>
        public void PushGizmoState()
        {
            _ = Channel?.SendGizmoStateAsync(GizmoMode, (byte)(IsGizmoLocal ? 1 : 0));
        }

        /// <summary>設定(PerUser)から復元した初期値を、イベントを起こさずに入れる。</summary>
        public void InitializeGizmoLocal(bool local) => IsGizmoLocal = local;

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
