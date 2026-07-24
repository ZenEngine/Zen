using System.Buffers.Binary;
using System.Collections.Generic;
using System.Net;
using System.Net.Sockets;
using System.Text;
using ZenEditor.Generated.Cpp; // IPC メッセージの生成 Writer/Reader(EditorLinkMessages.h が単一真実)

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
    /// エディタが listen、ランタイム(Zen-Entry.exe)が connect。1 接続で双方向に流す。
    /// フレーム: <c>[int32 payloadLen][int32 msgType][payload]</c>(リトルエンディアン)。
    /// 本文は ZPRB blob(C++ EditorLinkMessages.h が単一真実。生成 Writer/Reader を使い手書き
    /// エンコード/デコードはしない)。例外: Hello=素の UTF-8、SceneSync=専用 op ストリーム。
    /// ランタイム未接続でも例外で落ちないよう全てベストエフォート。
    /// </summary>
    public sealed class RuntimeChannel : IAsyncDisposable
    {
        // メッセージ種別の中央 enum は**廃止**: フレームの type スロットは typeKey(ZNSTRUCT 完全修飾名の
        // FNV-1a。生成 Writer/Reader の TypeKey 定数=C++ ProductTraits<T>::kTypeKey と同値)。
        // 中央採番も予約キーも無いので、プラグイン/新モジュールはメッセージ struct を宣言して
        // ハンドラを足すだけでよい(ハンドシェイク=TCP 接続そのもの)。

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
        /// ランタイムのビューポートクリックで確定したピック結果。<see cref="EntityId"/> は SceneSync の
        /// EntityId(uint64)そのまま(0 = 何もない場所をクリック)。<see cref="Modifiers"/> は bit0=Ctrl, bit1=Shift。
        /// </summary>
        public readonly record struct RuntimePickResult(ulong EntityId, byte Modifiers);

        /// <summary>
        /// ギズモで動かされた transform(**ローカル TRS**)。<see cref="EntityId"/> はエディタ採番の id
        /// (ランタイム側が <c>ToEditorId</c> で変換済み)。
        /// </summary>
        public readonly record struct RuntimeTransformChanged(
            ulong EntityId,
            TransformPhase Phase,
            float Tx, float Ty, float Tz,
            float Qx, float Qy, float Qz, float Qw,
            float Sx, float Sy, float Sz);

        /// <summary>
        /// ランタイムから届いた 1 行のログ。<see cref="Verbosity"/> は C++ <c>zen::LogLevel</c>(Trace=0..Fatal=5)
        /// の値そのまま。エディタの <c>LogLevel</c> と値が一致するのでそのままキャストできる。
        /// </summary>
        public readonly record struct RuntimeLogMessage(byte Verbosity, string Category, string Message);

        /// <summary>listen ポート。0 で OS 任せ(テスト用。実際の値は <see cref="BoundPort"/>)。</summary>
        public int Port { get; init; } = 51234;

        /// <summary>実際に bind されたポート(0 なら未起動)。</summary>
        public int BoundPort => (_listener?.LocalEndpoint as IPEndPoint)?.Port ?? 0;

        /// <summary>ランタイムが接続したとき。</summary>
        public event Action? RuntimeConnected;

        /// <summary>ランタイムのログを受信したとき(任意スレッド。UI 側でマーシャリングすること)。</summary>
        public event Action<RuntimeLogMessage>? LogReceived;

        /// <summary>
        /// ランタイムのコンソールカタログを受信したとき(接続直後に一度・任意スレッド)。
        /// エディタのコンソール入力補完に使う。UI 側でマーシャリングすること。
        /// </summary>
        public event Action<IReadOnlyList<ConsoleCommandInfo>>? ConsoleCatalogReceived;

        /// <summary>ランタイムから通知(トースト)を受信したとき(任意スレッド。UI 側でマーシャリングすること)。</summary>
        public event Action<RuntimeNotification>? NotificationReceived;

        /// <summary>ランタイムのピック結果を受信したとき(任意スレッド。UI 側でマーシャリングすること)。</summary>
        public event Action<RuntimePickResult>? PickResultReceived;

        /// <summary>ギズモ操作の transform を受信したとき(任意スレッド。UI 側でマーシャリングすること)。</summary>
        public event Action<RuntimeTransformChanged>? TransformChangedReceived;

        /// <summary>
        /// ランタイムからコマンド起動要求を受信したとき(任意スレッド。UI 側でマーシャリングすること)。
        /// 埋め込みビューポートにフォーカスがある間のグローバルショートカット(Ctrl+Z=Undo 等)を届ける経路。
        /// 引数は ICommandRegistry のコマンド id(例: "Undo.Undo")。
        /// </summary>
        public event Action<string>? EditorCommandReceived;

        /// <summary>アセットプレビュー窓の準備完了(sessionId, hwnd)。埋め込み(SetParent)対象の第 2 窓。</summary>
        public event Action<ulong, ulong>? MeshPreviewReadyReceived;

        public RuntimeChannel()
        {
            RegisterBuiltinHandlers();
        }

        private TcpListener? _listener;
        private NetworkStream? _stream;
        private readonly CancellationTokenSource _cts = new();
        private readonly SemaphoreSlim _writeLock = new(1, 1);

        /// <summary>listen を開始する(ベストエフォート。失敗してもエディタは継続)。</summary>
        public void Start()
        {
            try
            {
                _listener = new TcpListener(IPAddress.Loopback, Port);
                _listener.Start();
                _ = AcceptLoopAsync(_cts.Token);
            }
            catch
            {
                _listener = null;
            }
        }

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

                _stream = client.GetStream();
                RuntimeConnected?.Invoke();
                _ = ReadLoopAsync(client, _stream, ct);
            }
        }

        private async Task ReadLoopAsync(TcpClient client, NetworkStream stream, CancellationToken ct)
        {
            var header = new byte[8];
            try
            {
                while (!ct.IsCancellationRequested)
                {
                    await stream.ReadExactlyAsync(header, ct);
                    int length = BinaryPrimitives.ReadInt32LittleEndian(header.AsSpan(0, 4));
                    int type = BinaryPrimitives.ReadInt32LittleEndian(header.AsSpan(4, 4));

                    byte[] payload = length > 0 ? new byte[length] : Array.Empty<byte>();
                    if (length > 0)
                    {
                        await stream.ReadExactlyAsync(payload, ct);
                    }
                    Dispatch(unchecked((uint)type), payload);
                }
            }
            catch
            {
                // 切断 / キャンセル。
            }
            finally
            {
                client.Dispose();
            }
        }

        //--- 受信の登録制ディスパッチ(gRPC のサービス登録と同じ形。中央 switch を持たない)---

        private readonly Dictionary<uint, Action<byte[]>> _handlers = new();

        /// <summary>
        /// メッセージ型 <typeparamref name="T"/> のハンドラを登録する(typeKey は型が知っている)。
        /// blob の検証付き復号はここで済ませ、ハンドラは正しい入力だけを見る(version 不一致/破損は破棄)。
        /// プラグインは自分の <c>ZNSTRUCT(Product, CsReader)</c> を宣言してこれを呼ぶだけでよい。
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
        public void Off<T>() where T : IZenIpcMessage<T> => _handlers.Remove(T.TypeKey);

        // 組み込みメッセージ → 既存イベントの橋渡し(コンストラクタで一度だけ登録)。
        // イベント API は購読側(App)の互換のために残す —— 増えるのはこの登録行だけで、
        // 受信経路そのものは型ごとの分岐を持たない。
        private void RegisterBuiltinHandlers()
        {
            On<LogMsgReader>(log =>
                LogReceived?.Invoke(new RuntimeLogMessage(log.Level, log.Category, log.Message)));

            On<ConsoleCatalogMsgReader>(catalog =>
            {
                var list = new List<ConsoleCommandInfo>(catalog.Entries.Length);
                foreach (ConsoleCatalogEntryItem entry in catalog.Entries)
                {
                    list.Add(new ConsoleCommandInfo(
                        entry.Kind == 1, entry.ValueType, entry.Name, entry.Help, entry.Value));
                }
                ConsoleCatalogReceived?.Invoke(list);
            });

            On<NotificationMsgReader>(notification =>
                NotificationReceived?.Invoke(new RuntimeNotification(
                    notification.Severity, notification.Message,
                    notification.LinkLabel, notification.LinkPath)));

            On<PickResultMsgReader>(pick =>
                PickResultReceived?.Invoke(new RuntimePickResult(pick.EntityId, pick.Modifiers)));

            On<TransformChangedMsgReader>(transform =>
                TransformChangedReceived?.Invoke(new RuntimeTransformChanged(
                    transform.EntityId, (TransformPhase)transform.Phase,
                    transform.Tx, transform.Ty, transform.Tz,
                    transform.Qx, transform.Qy, transform.Qz, transform.Qw,
                    transform.Sx, transform.Sy, transform.Sz)));

            On<EditorCommandMsgReader>(command =>
            {
                if (command.CommandId.Length > 0)
                {
                    EditorCommandReceived?.Invoke(command.CommandId);
                }
            });

            On<MeshPreviewReadyMsgReader>(ready =>
                MeshPreviewReadyReceived?.Invoke(ready.SessionId, ready.Hwnd));
        }

        private void Dispatch(uint typeKey, byte[] payload)
        {
            // 受け手がいなければ無視(送り手が新しい = このエディタが知らないメッセージ)。
            if (_handlers.TryGetValue(typeKey, out Action<byte[]>? handler))
            {
                handler(payload);
            }
        }

        //--- シーン同期 op(旧 SceneSync ストリームを型付きメッセージへ統合。1 op = 1 フレーム)---
        // 順序は TCP + ランタイム受信キューが保証する。編集側の ChangeStamp は wire に載せない
        // (ランタイムは元から読み飛ばしており、エコーバックも無い=エディタ内の帳簿)。

        /// <summary>レベルロード開始(スナップショット先頭)。ランタイムは World を空にする。</summary>
        public Task SendSceneBeginLoadAsync(ulong levelLow, ulong levelHigh) =>
            SendAsync(SceneBeginLoadMsgWriter.TypeKey,
                new SceneBeginLoadMsgWriter { Level = new ZProductGuid(levelLow, levelHigh) }.Build());

        /// <summary>レベルロード終了(スナップショット末尾)。</summary>
        public Task SendSceneEndLoadAsync() =>
            SendAsync(SceneEndLoadMsgWriter.TypeKey, new SceneEndLoadMsgWriter().Build());

        /// <summary>エンティティ生成(parentId=0 はルート)。</summary>
        public Task SendSceneSpawnAsync(ulong entityId, ulong parentId, int index, string name) =>
            SendAsync(SceneSpawnMsgWriter.TypeKey, new SceneSpawnMsgWriter
            {
                EntityId = entityId,
                ParentId = parentId,
                Index = index,
                Name = name,
            }.Build());

        /// <summary>エンティティ破棄(サブツリーごと)。</summary>
        public Task SendSceneDestroyAsync(ulong entityId) =>
            SendAsync(SceneDestroyMsgWriter.TypeKey,
                new SceneDestroyMsgWriter { EntityId = entityId }.Build());

        /// <summary>エンティティ改名。</summary>
        public Task SendSceneRenameAsync(ulong entityId, string name) =>
            SendAsync(SceneRenameMsgWriter.TypeKey,
                new SceneRenameMsgWriter { EntityId = entityId, Name = name }.Build());

        /// <summary>親付け替え(parentId=0 はルート)。</summary>
        public Task SendSceneReparentAsync(ulong entityId, ulong parentId, int index) =>
            SendAsync(SceneReparentMsgWriter.TypeKey, new SceneReparentMsgWriter
            {
                EntityId = entityId,
                ParentId = parentId,
                Index = index,
            }.Build());

        /// <summary>コンポーネント付与/更新(upsert)。fields = ZTFS v2 full doc。</summary>
        public Task SendSceneAttachComponentAsync(ulong entityId, string componentTypeName, byte[] fields)
        {
            var writer = new SceneAttachComponentMsgWriter
            {
                EntityId = entityId,
                ComponentTypeName = componentTypeName,
            };
            writer.Fields.AddRange(fields);
            return SendAsync(SceneAttachComponentMsgWriter.TypeKey, writer.Build());
        }

        /// <summary>コンポーネント除去。</summary>
        public Task SendSceneDetachComponentAsync(ulong entityId, string componentTypeName) =>
            SendAsync(SceneDetachComponentMsgWriter.TypeKey, new SceneDetachComponentMsgWriter
            {
                EntityId = entityId,
                ComponentTypeName = componentTypeName,
            }.Build());

        /// <summary>アセットパス登録(Guid → cooked 絶対パス。ホットリロードの再解決も起こす)。</summary>
        public Task SendSceneRegisterAssetPathAsync(ulong assetLow, ulong assetHigh, string absolutePath) =>
            SendAsync(SceneRegisterAssetPathMsgWriter.TypeKey, new SceneRegisterAssetPathMsgWriter
            {
                Asset = new ZProductGuid(assetLow, assetHigh),
                AbsolutePath = absolutePath,
            }.Build());

        /// <summary>
        /// ランタイムのコンソールコマンドを実行する(例: "r.DebugView 1")。実行結果はランタイムの
        /// ログ転送(<see cref="LogReceived"/>)経由で Output Log に届く。未接続なら何もしない。
        /// </summary>
        public Task SendConsoleCommandAsync(string commandLine) =>
            SendAsync(ConsoleCommandMsgWriter.TypeKey,
                new ConsoleCommandMsgWriter { CommandLine = commandLine }.Build());

        /// <summary>
        /// 選択セットをランタイムへ送る(選択アウトラインの表示対象)。本文: [i32 count][u64 entityId]…。
        /// 空リスト = 選択解除。未接続なら何もしない。
        /// </summary>
        /// <summary>
        /// アセットプレビュー窓を開いてメッシュを表示する。sessionId=接続エポックごとの採番(古い
        /// <see cref="MeshPreviewReadyReceived"/> を破棄する鍵)、requestId=単調増加(ランタイムが
        /// 最新以外のロード完了を破棄する鍵)。未接続なら何もしない。
        /// </summary>
        public Task SendOpenMeshPreviewAsync(ulong sessionId, ulong requestId, ulong guidLow, ulong guidHigh)
        {
            return SendAsync(OpenMeshPreviewMsgWriter.TypeKey, new OpenMeshPreviewMsgWriter
            {
                SessionId = sessionId,
                RequestId = requestId,
                AssetGuid = new ZProductGuid(guidLow, guidHigh),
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

        /// <summary>アセットプレビュー窓を閉じる(ランタイム側は非表示=窓/スワップチェーン保持)。</summary>
        public Task SendCloseMeshPreviewAsync(ulong sessionId) =>
            SendAsync(CloseMeshPreviewMsgWriter.TypeKey,
                new CloseMeshPreviewMsgWriter { SessionId = sessionId }.Build());

        public Task SendSetSelectionAsync(IReadOnlyList<ulong> entityIds)
        {
            var writer = new SetSelectionMsgWriter();
            writer.EntityIds.AddRange(entityIds);
            return SendAsync(SetSelectionMsgWriter.TypeKey, writer.Build());
        }

        private async Task SendAsync(uint typeKey, byte[] payload)
        {
            NetworkStream? stream = _stream;
            if (stream == null)
            {
                return;
            }

            var frame = new byte[8 + payload.Length];
            BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(0, 4), payload.Length);
            BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(4, 4), unchecked((int)typeKey));
            payload.CopyTo(frame.AsSpan(8));

            await _writeLock.WaitAsync();
            try
            {
                await stream.WriteAsync(frame);
                await stream.FlushAsync();
            }
            catch
            {
                // 切断。
            }
            finally
            {
                _writeLock.Release();
            }
        }

        public async ValueTask DisposeAsync()
        {
            try { _cts.Cancel(); } catch { /* ignore */ }
            _listener?.Stop();
            _stream?.Dispose();
            _cts.Dispose();
            _writeLock.Dispose();
            await Task.CompletedTask;
        }
    }
}
