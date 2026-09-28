using System;
using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Net;
using System.Net.Sockets;
using System.Text;
using ZenEditor.Generated.Cpp; // IPC メッセージの生成 Writer/Reader(EditorLinkMessages.h が単一真実)
using ZenEditor.Mathematics;

namespace ZenEditor.Ipc
{
    /// <summary>
    /// ランタイムがサポートするコンソールエントリ 1 件(接続時にカタログとして届く)。
    /// <see cref="IsCVar"/> が true なら CVar(<see cref="Type"/> は <c>zen::CVarType</c>: 0=Int,1=Float,2=Bool,3=String、
    /// <see cref="Value"/> は現在値文字列)、false ならコマンド(<see cref="Type"/>=0xFF・<see cref="Value"/> は空)。
    /// </summary>
    public sealed record ConsoleCommandInfo(bool IsCVar, byte Type, string Name, string Help, string Value);

    /// <summary>
    /// ランタイムから届いた通知1件(エディタ内トースト用)。<see cref="Severity"/> は C++/C# 共通の
    /// ToastSeverity(0=Info,1=Success,2=Warning,3=Error)。<see cref="LinkPath"/> が非空なら
    /// <see cref="LinkLabel"/> をクリック可能リンクとして表示し、OS 関連付けアプリで開く(例: .wpix→PIX)。
    /// GPUキャプチャ完了などに使う(将来スクリーンショット等も)。
    /// </summary>
    public readonly record struct RuntimeNotification(byte Severity, string Message, string LinkLabel, string LinkPath);

    /// <summary>
    /// エディタ⇔ランタイムの生 TCP チャネル(全二重・長さ前置きフレーム)。gRPC を置き換える最小実装。
    /// エディタが listen、ランタイム(Zen-Entry.exe)が connect。**接続は複数**あり得る(接続 1 本 = 1 <see cref="RuntimeTarget"/>。
    /// 最初の 1 通 TargetHello で身元を確定する)。既存の <see cref="On{T}"/> / SendXxx / <see cref="RuntimeConnected"/> は
    /// **編集ビューポート(固定の接続先)**が宛先。操作対象(ユーザーが選ぶ)向けは RuntimeChannel.Targets.cs。
    /// ポートは固定しない(既定 0 = OS 任せ)。起動するランタイムへ <see cref="BoundPort"/> を
    /// <c>--editorlink=&lt;port&gt;</c> で渡す(Docs/Design/RuntimeTargets.md §4。固定ポートは複数エディタで混線する)。
    /// フレーム: <c>[int32 payloadLen][int32 msgType][payload]</c>(リトルエンディアン)。
    /// 本文は ZPRB blob(C++ EditorLinkMessages.h が単一真実。生成 Writer/Reader を使い手書き
    /// エンコード/デコードはしない)。
    /// ランタイム未接続でも例外で落ちないよう全てベストエフォート。
    /// </summary>
    public sealed partial class RuntimeChannel : IAsyncDisposable
    {
        // メッセージ種別の中央 enum は**廃止**: フレームの type スロットは typeKey(ZNSTRUCT 完全修飾名の
        // FNV-1a。生成 Writer/Reader の TypeKey 定数=C++ ProductTraits<T>::kTypeKey と同値)。
        // 中央採番も予約キーも無いので、プラグイン/新モジュールはメッセージ struct を宣言して
        // ハンドラを足すだけでよい(最初の 1 通だけは身元 TargetHello と決まっている)。

        /// <summary>
        /// ギズモ操作の段階(C++ <c>GizmoTransformPhase</c> と一致)。
        /// <see cref="Begin"/> は**ドラッグ開始前**の値を運ぶ —— 受け手はこれをスナップショットとして持ち、
        /// <see cref="Commit"/> のときに一度そこへ戻してから確定値を適用する(そうしないと Undo が
        /// 「最後の Live 値」までしか戻らない)。
        /// </summary>
        public enum TransformPhase : byte
        {
            Begin = 0,
            Live = 1,
            Commit = 2,
        }

        /// <summary>
        /// 1 フレームの payload 上限(C++ 側 <c>MaxFrameBytes</c> と同値)。**両側・両方向**で強制する:
        /// 受信は違反で切断、送信は違反で拒否(Docs/Design/Operations.md §5)。
        /// </summary>
        public const int MaxFrameBytes = 16 * 1024 * 1024;

        /// <summary>フレーム上限違反(受信=切断、送信=拒否)の通知。ログ用。</summary>
        public event Action<string>? FrameRejected;

        /// <summary>listen ポート。既定 0 = OS 任せ(実際の値は <see cref="BoundPort"/>)。</summary>
        public int Port { get; init; }

        /// <summary>実際に bind されたポート(0 なら未起動)。</summary>
        public int BoundPort => (_listener?.LocalEndpoint as IPEndPoint)?.Port ?? 0;

        /// <summary>
        /// 編集ビューポートのランタイムが接続したとき(身元確認後・受信スレッドで呼ばれる。<see cref="ConnectionEpoch"/> は
        /// 発火前に進んでいる)。他のターゲットの接続は <c>TargetsChanged</c>。
        /// </summary>
        public event Action? RuntimeConnected;

        /// <summary>
        /// 接続エポック(編集ビューポートの接続ごとに 1 増える。0 = 一度も接続していない)。ランタイム側の採番(ストローク id 等)は
        /// 再接続で 1 からやり直すので、受け手はこれを鍵に混ぜて前の接続の残りと区別する。
        /// </summary>
        public long ConnectionEpoch => Interlocked.Read(ref _connectionEpoch);

        /// <summary>
        /// いま呼ばれている受信ハンドラのメッセージが届いた接続のエポック(<see cref="On{T}"/> のハンドラ内でだけ有効。
        /// 外では 0)。古い接続の読みループが遅れて配る分も、自分の接続のエポックで区別できる。
        /// </summary>
        public long DispatchConnectionEpoch => t_dispatchEpoch;

        private long _connectionEpoch;
        [ThreadStatic] private static long t_dispatchEpoch;
        private volatile bool _disposed;

        // 受信は **登録制のみ**(2026-07-31 にイベント翻訳層を全廃)。機能側が生成 Reader(public)で
        // <see cref="On{T}"/> を直接呼ぶ — C++ 側 Messages().Register<T> と対称。record への詰め替えは無い。

        private TcpListener? _listener;
        private readonly CancellationTokenSource _cts = new();

        /// <summary>
        /// listen を開始する。失敗してもエディタは継続するが、**黙らない**: false を返し理由を
        /// <see cref="StartError"/> に残す(呼び出し側がエラー表示する。ランタイムには --editorlink を渡さない)。
        /// </summary>
        public bool Start()
        {
            try
            {
                _listener = new TcpListener(IPAddress.Loopback, Port);
                _listener.Start();
                StartError = null;
                _ = AcceptLoopAsync(_cts.Token);
                return true;
            }
            catch (Exception ex)
            {
                _listener = null;
                StartError = ex.Message;
                return false;
            }
        }

        /// <summary>直近の <see cref="Start"/> が失敗した理由(成功/未実行なら null)。</summary>
        public string? StartError { get; private set; }

        private async Task AcceptLoopAsync(CancellationToken ct)
        {
            while (!ct.IsCancellationRequested && _listener != null)
            {
                TcpClient client;
                try
                {
                    client = await _listener.AcceptTcpClientAsync(ct);
                }
                catch
                {
                    break; // listener 停止 / キャンセル。
                }

                // 接続ごとに独立した受信ループ(身元確認 → 配送)。RuntimeChannel.Targets.cs。
                _ = RunSessionAsync(client, ct);
            }
        }

        //--- 受信の登録制ディスパッチ(gRPC のサービス登録と同じ形。中央 switch を持たない)---

        // On/Off は UI スレッド、Dispatch はソケット読みスレッドから触るので並行辞書にする。
        private readonly ConcurrentDictionary<uint, Action<byte[]>> _handlers = new();

        /// <summary>
        /// メッセージ型 <typeparamref name="T"/> のハンドラを登録する(typeKey は型が知っている)。
        /// blob の検証付き復号はここで済ませ、ハンドラは正しい入力だけを見る(version 不一致/破損は破棄)。
        /// 機能モジュールは自分が受ける <c>ZNSTRUCT(Product, CsReader)</c> の生成 Reader でこれを呼ぶだけでよい
        /// (C++ 側 <c>Messages().Register&lt;T&gt;</c> と対称)。
        /// **1 型 1 ハンドラ**(後勝ち)。ハンドラは**ソケット読みスレッド**で呼ばれる — UI を触るなら
        /// 呼び出し側で Dispatcher へマーシャリングすること。
        /// </summary>
        public void On<T>(Action<T> handler) where T : IZenIpcMessage<T>
        {
            _handlers[T.TypeKey] = payload =>
            {
                if (T.TryRead(payload, out T message))
                {
                    handler(message);
                }
            };
        }

        /// <summary>型 <typeparamref name="T"/> のハンドラを外す。</summary>
        public void Off<T>() where T : IZenIpcMessage<T> => _handlers.TryRemove(T.TypeKey, out _);

        //--- シーン同期 op(旧 SceneSync ストリームを型付きメッセージへ統合。1 op = 1 フレーム)---
        // 順序は TCP + ランタイム受信キューが保証する。編集側の ChangeStamp は wire に載せない
        // (ランタイムは元から読み飛ばしており、エコーバックも無い=エディタ内の帳簿)。

        /// <summary>レベルロード開始(スナップショット先頭)。ランタイムは World を空にする。</summary>
        public Task SendSceneBeginLoadAsync(AssetId level) =>
            SendAsync(SceneBeginLoadMsgWriter.TypeKey,
                new SceneBeginLoadMsgWriter { Level = level }.Build());

        /// <summary>レベルロード終了(スナップショット末尾)。</summary>
        public Task SendSceneEndLoadAsync() =>
            SendAsync(SceneEndLoadMsgWriter.TypeKey, new SceneEndLoadMsgWriter().Build());

        /// <summary>エンティティ生成(parentId=0 はルート)。</summary>
        public Task SendSceneSpawnAsync(ulong entityId, ulong parentId, int index, string name, bool visible = true) =>
            SendAsync(SceneSpawnMsgWriter.TypeKey, new SceneSpawnMsgWriter
            {
                EntityId = entityId,
                ParentId = parentId,
                Index = index,
                Name = name,
                Visible = (byte)(visible ? 1 : 0),
            }.Build());

        /// <summary>エンティティ破棄(サブツリーごと)。</summary>
        public Task SendSceneDestroyAsync(ulong entityId) =>
            SendAsync(SceneDestroyMsgWriter.TypeKey,
                new SceneDestroyMsgWriter { EntityId = entityId }.Build());

        /// <summary>エンティティ改名。</summary>
        public Task SendSceneRenameAsync(ulong entityId, string name) =>
            SendAsync(SceneRenameMsgWriter.TypeKey,
                new SceneRenameMsgWriter { EntityId = entityId, Name = name }.Build());

        /// <summary>可視性(visible=永続 / editorHidden=一時)。階層合成はランタイム側。</summary>
        /// <summary>エンティティ完成(Spawn + 全 AttachComponent の後)。ランタイムの NotifyEntityReady に対応。</summary>
        public Task SendSceneEntityReadyAsync(ulong entityId) =>
            SendAsync(SceneEntityReadyMsgWriter.TypeKey, new SceneEntityReadyMsgWriter { EntityId = entityId }.Build());

        public Task SendSceneSetVisibilityAsync(ulong entityId, bool visible, bool editorHidden) =>
            SendAsync(SceneSetVisibilityMsgWriter.TypeKey, new SceneSetVisibilityMsgWriter
            {
                EntityId = entityId,
                Visible = (byte)(visible ? 1 : 0),
                EditorHidden = (byte)(editorHidden ? 1 : 0),
            }.Build());

        /// <summary>親付け替え(parentId=0 はルート)。</summary>
        public Task SendSceneReparentAsync(ulong entityId, ulong parentId, int index) =>
            SendAsync(SceneReparentMsgWriter.TypeKey, new SceneReparentMsgWriter
            {
                EntityId = entityId,
                ParentId = parentId,
                Index = index,
            }.Build());

        /// <summary>コンポーネント付与/更新。fields = ZTFS v2 full doc。componentId = 個体(同じ id = その個体の更新、初めての id = 新しい個体)。</summary>
        public Task SendSceneAttachComponentAsync(ulong entityId, string componentTypeName, byte[] fields, ulong componentId = 0)
        {
            var writer = new SceneAttachComponentMsgWriter
            {
                EntityId = entityId,
                ComponentTypeName = componentTypeName,
                ComponentId = componentId, // オブジェクト参照の解決キー(セッションのコンポーネント id)
            };
            writer.Fields.AddRange(fields);
            return SendAsync(SceneAttachComponentMsgWriter.TypeKey, writer.Build());
        }

        /// <summary>コンポーネント除去。componentId = 外す個体(0 = その型の最初の 1 個)。</summary>
        public Task SendSceneDetachComponentAsync(ulong entityId, string componentTypeName, ulong componentId = 0) =>
            SendAsync(SceneDetachComponentMsgWriter.TypeKey, new SceneDetachComponentMsgWriter
            {
                EntityId = entityId,
                ComponentTypeName = componentTypeName,
                ComponentId = componentId,
            }.Build());

        /// <summary>
        /// 起動構成(レベル設定・プロジェクト設定の既定の Experience と既定の GameRules。全状態。Docs/Design/GameFramework.md §3)。
        /// </summary>
        public Task SendSceneGameSettingsAsync(
            byte levelChoice, AssetId levelExperience, AssetId projectExperience, string projectDefaultRules,
            IReadOnlyList<CollisionChannelInfo>? collisionChannels = null,
            IReadOnlyList<CollisionPresetInfo>? collisionPresets = null)
        {
            var writer = new SceneGameSettingsMsgWriter
            {
                LevelExperienceChoice = levelChoice,
                LevelExperience = levelExperience,
                ProjectExperience = projectExperience,
                ProjectDefaultRules = projectDefaultRules,
            };
            // 衝突チャネル/プリセット(Docs/Design/CollisionChannels.md。全状態を毎回送る)。
            foreach (CollisionChannelInfo channel in collisionChannels ?? Array.Empty<CollisionChannelInfo>())
            {
                writer.CollisionChannels.Add(new SceneCollisionChannelEntryData
                {
                    Name = channel.Name,
                    Bit = channel.Bit,
                    DefaultResponse = channel.DefaultResponse,
                });
            }
            foreach (CollisionPresetInfo preset in collisionPresets ?? Array.Empty<CollisionPresetInfo>())
            {
                writer.CollisionPresets.Add(new SceneCollisionPresetEntryData
                {
                    Name = preset.Name,
                    ObjectChannel = preset.ObjectChannel,
                    Responses = preset.Responses,
                });
            }
            return SendAsync(SceneGameSettingsMsgWriter.TypeKey, writer.Build());
        }

        /// <summary>アセットパス登録(Guid → cooked 絶対パス。ホットリロードの再解決も起こす)。</summary>
        public Task SendSceneRegisterAssetPathAsync(AssetId asset, string absolutePath) =>
            SendAsync(SceneRegisterAssetPathMsgWriter.TypeKey, new SceneRegisterAssetPathMsgWriter
            {
                Asset = asset,
                AbsolutePath = absolutePath,
            }.Build());

        /// <summary>
        /// ランタイムのコンソールコマンドを実行する(例: "viewport.viewmode 2")。実行結果はランタイムの
        /// ログ転送(<see cref="LogReceived"/>)経由で Output Log に届く。未接続なら何もしない。
        /// </summary>
        public Task SendConsoleCommandAsync(string commandLine, ulong requestId = 0) =>
            SendAsync(ConsoleCommandMsgWriter.TypeKey,
                new ConsoleCommandMsgWriter { CommandLine = commandLine, RequestId = requestId }.Build());

        /// <summary>viewport のスクリーンショット要求(応答は ViewportCaptureReadyMsg、requestId で相関)。</summary>
        /// <summary>
        /// viewport の PNG を要求する。<paramref name="assetPreview"/> = false: sessionId 0 = メイン / それ以外 = シーンペイン、
        /// true: sessionId = アセットプレビュー窓(AssetPreviewService の番号)。
        /// </summary>
        public Task SendCaptureViewportAsync(ulong requestId, ulong sessionId, uint maxWidth, uint maxHeight, bool assetPreview = false) =>
            SendAsync(CaptureViewportMsgWriter.TypeKey, new CaptureViewportMsgWriter
            {
                RequestId = requestId,
                SessionId = sessionId,
                MaxWidth = maxWidth,
                MaxHeight = maxHeight,
                Source = assetPreview ? 1u : 0u,
            }.Build());

        /// <summary>
        /// ギズモ共有状態をランタイムへ送る(双方向 LWW のエディタ → ランタイム便。常に全量)。
        /// mode: 0=Translate 1=Rotate 2=Scale / space: 0=World 1=Local。未接続なら何もしない。
        /// </summary>
        public Task SendGizmoStateAsync(byte mode, byte space) =>
            SendAsync(SetGizmoStateMsgWriter.TypeKey,
                new SetGizmoStateMsgWriter { Mode = mode, Space = space }.Build());

        /// <summary>
        /// 選択セットをランタイムへ送る(選択アウトラインの表示対象)。本文: [i32 count][u64 entityId]…。
        /// 空リスト = 選択解除。未接続なら何もしない。
        /// </summary>
        /// <summary>
        /// アセットプレビュー窓を開いてメッシュを表示する。sessionId=接続エポックごとの採番(古い
        /// <see cref="MeshPreviewReadyReceived"/> を破棄する鍵)、requestId=単調増加(ランタイムが
        /// 最新以外のロード完了を破棄する鍵)。未接続なら何もしない。
        /// </summary>
        /// <param name="assetType">アセット型 fourCC(0 = StaticMesh 既定・'PRFB' = Prefab をインスタンス化)。</param>
        /// <summary>
        /// アセットのサムネイル描画を要求する(RenderAssetThumbnail フレーム)。結果は
        /// <see cref="ThumbnailReadyReceived"/>(失敗=タイムアウト等は返信なし。呼び出し側は再要求可)。
        /// assetType はアセット型の fourCC('HSTM'/'PRFB'/'MATL')。
        /// </summary>
        public Task SendRenderAssetThumbnailAsync(AssetId assetId, uint assetType, uint size = 256,
            AssetId skeleton = default, AssetId skinnedMesh = default)
        {
            return SendAsync(RenderAssetThumbnailMsgWriter.TypeKey, new RenderAssetThumbnailMsgWriter
            {
                AssetGuid = assetId,
                AssetType = assetType,
                Size = size,
                SkeletonGuid = skeleton,       // AnimClip 専用(エディタ解決済み)
                SkinnedMeshGuid = skinnedMesh, // 同上。無効 = ボーンのみ
            }.Build());
        }

        /// <summary>配置プレビュー開始(ドラッグ突入。ランタイムがゴーストを生成)。未接続なら何もしない。</summary>
        public Task SendPlacementPreviewBeginAsync(AssetId assetId, uint assetType) =>
            SendAsync(PlacementPreviewBeginMsgWriter.TypeKey, new PlacementPreviewBeginMsgWriter
            {
                AssetGuid = assetId,
                AssetType = assetType,
            }.Build());

        /// <summary>配置プレビュー移動(ビューポート正規化 UV [0,1]・原点=左上)。</summary>
        public Task SendPlacementPreviewMoveAsync(float u, float v) =>
            SendAsync(PlacementPreviewMoveMsgWriter.TypeKey,
                new PlacementPreviewMoveMsgWriter { U = u, V = v }.Build());

        /// <summary>配置プレビュー終了(ゴースト破棄)。</summary>
        public Task SendPlacementPreviewEndAsync() =>
            SendAsync(PlacementPreviewEndMsgWriter.TypeKey, new PlacementPreviewEndMsgWriter().Build());

        public Task SendOpenMeshPreviewAsync(
            ulong sessionId, ulong requestId, AssetId assetId, uint assetType = 0)
        {
            return SendAsync(OpenMeshPreviewMsgWriter.TypeKey, new OpenMeshPreviewMsgWriter
            {
                SessionId = sessionId,
                RequestId = requestId,
                AssetGuid = assetId,
                AssetType = assetType,
            }.Build());
        }

        /// <summary>
        /// コリジョン表示オーバーライドをプレビュー窓へ送る(Generate/Clear 直後の**未保存**データの
        /// 即時表示。cook を待たない)。全配列空 = 「コリジョン無し」の表示(Clear)。保存→再 cook の
        /// リロードでランタイム側が破棄し cooked 表示へ戻る。レイアウトは凸包生成 API と同じ
        /// (ハル順連結 float3 + ハルごとの点数/インデックス数。index はハルローカル)。
        /// </summary>
        public Task SendMeshPreviewCollisionAsync(ulong sessionId,
            float[] pointsXyz, uint[] hullPointCounts, uint[] indices, uint[] hullIndexCounts)
        {
            var writer = new MeshPreviewCollisionMsgWriter { SessionId = sessionId };
            writer.HullPointCounts.AddRange(hullPointCounts);
            writer.HullIndexCounts.AddRange(hullIndexCounts);
            writer.PointsXyz.AddRange(pointsXyz);
            writer.Indices.AddRange(indices);
            return SendAsync(MeshPreviewCollisionMsgWriter.TypeKey, writer.Build());
        }

        /// <summary>
        /// 地形ブラシツールの状態(宣言的全量。ProceduralLandscape.md §8.2)。layerId = 書き込み先の編集層(空 = なし)、
        /// canWrite = その層に書けるか(false の間ランタイムはストロークを始めない)。
        /// </summary>
        public Task SendTerrainBrushToolAsync(bool enabled, byte mode, bool canWrite, AssetId layerId, float radius, float hardness,
            float strength, float targetHeight, float heightAlpha, float heightUnit, bool flattenFromStart = true, byte target = 0,
            bool penPressure = false, bool liveSession = false,
            byte falloff = 0, float buildup = 0.0f, byte shape = 0, float maskRotationRadians = 0.0f, float patternScale = 16.0f,
            bool invert = false) =>
            SendAsync(TerrainBrushToolMsgWriter.TypeKey, new TerrainBrushToolMsgWriter
            {
                Invert = (byte)(invert ? 1 : 0),
                Enabled = (byte)(enabled ? 1 : 0),
                Mode = mode,
                Target = target,
                PenPressure = (byte)(penPressure ? 1 : 0),
                LiveSession = (byte)(liveSession ? 1 : 0),
                CanWrite = (byte)(canWrite ? 1 : 0),
                FlattenFromStart = (byte)(flattenFromStart ? 1 : 0),
                LayerId = layerId,
                Radius = radius,
                Hardness = hardness,
                Strength = strength,
                TargetHeight = targetHeight,
                HeightAlpha = heightAlpha,
                HeightUnit = heightUnit,
                Falloff = falloff,
                Buildup = buildup,
                Shape = shape,
                MaskRotation = maskRotationRadians,
                PatternScale = patternScale,
            }.Build());

        /// <summary>ブラシのマスク画像(u8 グレースケール width×height。§13.13 形 = Alpha/Pattern)。空 = マスク無し。</summary>
        public Task SendTerrainBrushMaskAsync(int width, int height, byte[] data)
        {
            var writer = new TerrainBrushMaskMsgWriter
            {
                Width = (uint)Math.Max(0, width),
                Height = (uint)Math.Max(0, height),
            };
            writer.Data.AddRange(data);
            return SendAsync(TerrainBrushMaskMsgWriter.TypeKey, writer.Build());
        }

        /// <summary>
        /// WorldData の u8 層 1 ノードぶん(257²)をランタイムの GPU 常駐テクスチャへ上書きする(WorldData ペイント。
        /// ProceduralLandscape.md §13.5)。slot = 4..15(10..13 = Paint0..3)。
        /// </summary>
        public Task SendTerrainWorldDataUploadAsync(AssetId terrainId, uint slot, uint lod, uint gridX, uint gridZ, byte[] data)
        {
            var writer = new TerrainWorldDataUploadMsgWriter
            {
                TerrainGuid = terrainId,
                Slot = slot,
                Lod = lod,
                GridX = gridX,
                GridZ = gridZ,
            };
            writer.Data.AddRange(data);
            return SendAsync(TerrainWorldDataUploadMsgWriter.TypeKey, writer.Build());
        }

        /// <summary>
        /// 地形 Paint 層のセクタ差分(int16 LE 257²)を上書きする(Undo/Redo・復元)。sessionId = 直近の
        /// TerrainEditSessionBeganMsg の値(ランタイムは現セッション以外の上書きを捨てる)。
        /// </summary>
        public Task SendTerrainEditUploadDeltaAsync(uint sessionId, AssetId layerId, uint sectorX, uint sectorZ, byte[] delta, bool initial = false)
        {
            var writer = new TerrainEditUploadDeltaMsgWriter
            {
                SessionId = sessionId,
                LayerId = layerId,
                SectorX = sectorX,
                SectorZ = sectorZ,
                Initial = initial ? 1u : 0u,
            };
            writer.Delta.AddRange(delta);
            return SendAsync(TerrainEditUploadDeltaMsgWriter.TypeKey, writer.Build());
        }

        /// <summary>
        /// セッション外の層の変化を base へ足す(ProceduralLandscape.md §8.2 (e))。offsets = m・float32 257²(LE で送る)。
        /// sessionId が今のセッションでなければランタイムは捨てる。
        /// </summary>
        public Task SendTerrainEditBaseAdjustAsync(uint sessionId, uint sectorX, uint sectorZ, float[] offsets)
        {
            var writer = new TerrainEditBaseAdjustMsgWriter
            {
                SessionId = sessionId,
                SectorX = sectorX,
                SectorZ = sectorZ,
            };
            byte[] bytes = new byte[offsets.Length * sizeof(float)];
            Buffer.BlockCopy(offsets, 0, bytes, 0, bytes.Length); // x64 はリトルエンディアン(ランタイムと同じ)
            writer.Offsets.AddRange(bytes);
            return SendAsync(TerrainEditBaseAdjustMsgWriter.TypeKey, writer.Build());
        }

        /// <summary>
        /// 侵食ベイクを開始する(ProceduralLandscape.md §9 L7)。結果は TerrainEditSectorDeltaMsg(strokeId に最上位ビット)で
        /// 全セクタぶん届き、進行は TerrainErosionStatusMsg で届く。
        /// </summary>
        public Task SendTerrainErosionBakeAsync(uint seed, uint dropletCount, uint thermalIterations, float heightUnit) =>
            SendTerrainErosionBakeAsync(new TerrainErosionBakeOptions
            {
                Seed = seed,
                DropletCount = dropletCount,
                ThermalIterations = thermalIterations,
                HeightUnit = heightUnit,
            });

        /// <summary>侵食ベイクを全パラメータ指定で開始する(値は C++ TerrainErosionParams と 1:1)。</summary>
        public Task SendTerrainErosionBakeAsync(TerrainErosionBakeOptions o) =>
            SendAsync(TerrainErosionBakeMsgWriter.TypeKey, new TerrainErosionBakeMsgWriter
            {
                Seed = o.Seed,
                DropletCount = o.DropletCount,
                MaxLifetime = o.MaxLifetime,
                ErosionRadius = o.ErosionRadius,
                ThermalIterations = o.ThermalIterations,
                Inertia = o.Inertia,
                SedimentCapacityFactor = o.SedimentCapacityFactor,
                MinSedimentCapacity = o.MinSedimentCapacity,
                DepositSpeed = o.DepositSpeed,
                ErodeSpeed = o.ErodeSpeed,
                EvaporateSpeed = o.EvaporateSpeed,
                Gravity = o.Gravity,
                InitialWater = o.InitialWater,
                InitialSpeed = o.InitialSpeed,
                ThermalTalusTan = o.ThermalTalusTan,
                ThermalRate = o.ThermalRate,
                HeightUnit = o.HeightUnit,
            }.Build());

        /// <summary>アセットプレビュー窓を閉じる(ランタイム側は非表示=窓/スワップチェーン保持)。</summary>
        public Task SendCloseMeshPreviewAsync(ulong sessionId) =>
            SendAsync(CloseMeshPreviewMsgWriter.TypeKey,
                new CloseMeshPreviewMsgWriter { SessionId = sessionId }.Build());

        /// <summary>
        /// シーンビューポートペイン窓を開く(エディタ側スプリッタ分割の追加ペイン。1 ペイン=1 埋め込み窓)。
        /// 生成/再表示後に SceneViewportReady(sessionId, hwnd)が届く。未接続なら何もしない。
        /// </summary>
        public Task SendOpenSceneViewportAsync(ulong sessionId) =>
            SendAsync(OpenSceneViewportMsgWriter.TypeKey,
                new OpenSceneViewportMsgWriter { SessionId = sessionId }.Build());

        /// <summary>シーンビューポートペイン窓を閉じる(ランタイム側は非表示=窓/スワップチェーン保持)。</summary>
        public Task SendCloseSceneViewportAsync(ulong sessionId) =>
            SendAsync(CloseSceneViewportMsgWriter.TypeKey,
                new CloseSceneViewportMsgWriter { SessionId = sessionId }.Build());

        /// <summary>
        /// シーンビューポートペインの per-view 設定(宣言的全量)。変更のたび全量を送る
        /// (Ready 後の初期 push も同じ経路=再接続復元が 1 本)。viewMode は C++ ViewMode 値。
        /// axisView: 0=自由透視、1..6=Top/Bottom/Front/Back/Left/Right(正射影・軸固定)。
        /// </summary>
        public Task SendSceneViewportSettingsAsync(
            ulong sessionId, byte viewMode, bool showGrid, bool showEditorIcons, bool showViewAxes,
            byte axisView, uint showFlags) =>
            SendAsync(SetSceneViewportSettingsMsgWriter.TypeKey, new SetSceneViewportSettingsMsgWriter
            {
                SessionId = sessionId,
                ViewMode = viewMode,
                ShowGrid = (byte)(showGrid ? 1 : 0),
                ShowEditorIcons = (byte)(showEditorIcons ? 1 : 0),
                ShowViewAxes = (byte)(showViewAxes ? 1 : 0),
                AxisView = axisView,
                // 0 はランタイム側で「未設定 = 既定(全部 ON)」と解釈される契約なので、
                // 「全部 OFF」を送りたいときも 0 にはならない(親フラグだけ落ちた状態で表現される)。
                ShowFlags = showFlags,
            }.Build());

        /// <summary>
        /// アニメプレビューの表示対象(Skeleton/AnimClip の解決済みの組)。clip 無効 = Skeleton ビューア。
        /// OpenMeshPreview('SKEL'/'ANIM')の後に送る(TCP+ランタイム側 op キューが順序を保証)。
        /// </summary>
        public Task SendSetAnimPreviewContextAsync(
            ulong sessionId, ulong requestId, AssetId skeletonId, AssetId clipId,
            AssetId skinnedMeshId = default) =>
            SendAsync(SetAnimPreviewContextMsgWriter.TypeKey, new SetAnimPreviewContextMsgWriter
            {
                SessionId = sessionId,
                RequestId = requestId,
                SkeletonGuid = skeletonId,
                ClipGuid = clipId,
                SkinnedMeshGuid = skinnedMeshId, // 無効 = ボーンのみ(メッシュ重ね表示なし)
            }.Build());

        /// <summary>
        /// アニメプレビューの再生状態(宣言的全量)。time は seekSeq を進めたときだけランタイムが適用する
        /// (スクラブ)— 再生中の時刻の権威はランタイム(AnimPreviewTimeMsg)。
        /// </summary>
        public Task SendSetAnimPreviewStateAsync(ulong sessionId, bool playing, bool loop, float rate,
            float time, uint seekSeq, ulong selectedJointPathHash) =>
            SendAsync(SetAnimPreviewStateMsgWriter.TypeKey, new SetAnimPreviewStateMsgWriter
            {
                SessionId = sessionId,
                Playing = playing ? (byte)1 : (byte)0,
                Loop = loop ? (byte)1 : (byte)0,
                Rate = rate,
                Time = time,
                SeekSeq = seekSeq,
                SelectedJointPathHash = selectedJointPathHash,
            }.Build());

        /// <summary>
        /// Effect プレビューの状態(宣言的全量)。restartSeq を進めると最初から流し直す。loop = 粒が全部消えたら流し直す。
        /// floor = 足元に床を置く(深度衝突・ソフトフェードの確認用)。move = 発生源を円で動かす(移動距離で生む spawner の確認用)。
        /// paused = シミュレーションを止める。snapshotSeq を進めると粒を読み戻して EffectPreviewSnapshotMsg で返す(属性スプレッドシート)。
        /// </summary>
        public Task SendSetEffectPreviewStateAsync(ulong sessionId, uint restartSeq, bool loop, bool floor, bool move,
            bool paused = false, uint snapshotSeq = 0, byte[]? hiddenParts = null)
        {
            var writer = new SetEffectPreviewStateMsgWriter
            {
                SessionId = sessionId,
                RestartSeq = restartSeq,
                Loop = loop ? (byte)1 : (byte)0,
                Floor = floor ? (byte)1 : (byte)0,
                Move = move ? (byte)1 : (byte)0,
                Paused = paused ? (byte)1 : (byte)0,
                SnapshotSeq = snapshotSeq,
            };
            if (hiddenParts != null)
            {
                writer.HiddenParts.AddRange(hiddenParts); // 1 = 隠す(Hide / Solo)。空 = 全部描く
            }
            return SendAsync(SetEffectPreviewStateMsgWriter.TypeKey, writer.Build());
        }

        /// <summary>
        /// UI レイアウトのライブプレビューの状態(宣言的全量)。markup = オーサリング JSON(同じなら作り直さない)、
        /// selectedPath = 選択ノードのデータ子インデックス列("0/2/1"、ルート = ""、それ以外の文字列 = 選択なし)、
        /// designWidth/Height = 決めた解像度(論理 px。0 = 既定)。
        /// </summary>
        public Task SendSetUiLayoutPreviewStateAsync(
            ulong sessionId, string markup, string selectedPath, uint designWidth, uint designHeight) =>
            SendAsync(SetUiLayoutPreviewStateMsgWriter.TypeKey, new SetUiLayoutPreviewStateMsgWriter
            {
                SessionId = sessionId,
                Markup = markup,
                SelectedPath = selectedPath,
                DesignWidth = designWidth,
                DesignHeight = designHeight,
            }.Build());

        public Task SendSetSelectionAsync(IReadOnlyList<ulong> entityIds)
        {
            var writer = new SetSelectionMsgWriter();
            writer.EntityIds.AddRange(entityIds);
            return SendAsync(SetSelectionMsgWriter.TypeKey, writer.Build());
        }

        /// <summary>編集ビューポートへ送る(既存の SendXxx の宛先)。未接続なら何もしない。</summary>
        private Task SendAsync(uint typeKey, byte[] payload) => SendToAsync(EditorViewportTarget, typeKey, payload);

        public async ValueTask DisposeAsync()
        {
            _disposed = true;
            try { _cts.Cancel(); } catch { /* ignore */ }
            _listener?.Stop();
            CloseAllTargets();
            _cts.Dispose();
            await Task.CompletedTask;
        }
    }
}
