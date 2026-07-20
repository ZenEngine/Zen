using System.Buffers.Binary;
using System.Collections.Generic;
using System.Net;
using System.Net.Sockets;
using System.Text;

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
    /// 本文の符号化は将来エンジンの tagged-binary / リフレクション直列化に寄せる(今は Hello=UTF-8 のみ)。
    /// ランタイム未接続でも例外で落ちないよう全てベストエフォート。
    /// </summary>
    public sealed class RuntimeChannel : IAsyncDisposable
    {
        public enum MessageType
        {
            Hello = 1,
            SceneSync = 2,
            Log = 3,            // ランタイム → エディタのログ転送(C++ EditorRuntimeMessageType.Log と一致)。
            ConsoleCommand = 4, // エディタ → ランタイムのコンソールコマンド実行(payload = UTF-8 のコマンド行)。
            ConsoleCatalog = 5, // ランタイム → エディタのコンソールカタログ(接続時に一度。補完用)。
            Notification = 6,   // ランタイム → エディタの通知(トースト用。GPUキャプチャ完了など)。
            PickResult = 7,     // ランタイム → エディタのピック結果(ビューポートクリック。entityId + 修飾キー)。
            SetSelection = 8,   // エディタ → ランタイムの選択セット(アウトライン表示対象の entityId 群)。
            TransformChanged = 9, // ランタイム → エディタのギズモ書き戻し(entityId + phase + ローカル TRS)。
            EditorCommand = 10,   // ランタイム → エディタのコマンド転送(payload = UTF-8 のコマンド id。Ctrl+Z 等)。
            // アセットプレビュー窓(C++ EditorRuntimeMessageType と一致。型付き+ID=文字列コマンド不使用)。
            OpenMeshPreview = 11,  // エディタ → ランタイム: [u64 sessionId][u64 requestId][u64 guidLow][u64 guidHigh]
            CloseMeshPreview = 12, // エディタ → ランタイム: [u64 sessionId]
            MeshPreviewReady = 13, // ランタイム → エディタ: [u64 sessionId][u64 hwnd](埋め込み対象の第 2 窓)
        }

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

        /// <summary>Hello メッセージを受信したとき(本文テキスト)。</summary>
        public event Action<string>? HelloReceived;

        public event Action<byte[]>? SceneSyncReceived;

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
                    Dispatch((MessageType)type, payload);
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

        private void Dispatch(MessageType type, byte[] payload)
        {
            switch (type)
            {
                case MessageType.Hello:
                    HelloReceived?.Invoke(Encoding.UTF8.GetString(payload));
                    break;
                case MessageType.SceneSync:
                    SceneSyncReceived?.Invoke(payload);
                    break;
                case MessageType.Log:
                    if (TryDecodeLog(payload, out RuntimeLogMessage log))
                    {
                        LogReceived?.Invoke(log);
                    }
                    break;
                case MessageType.ConsoleCatalog:
                    if (TryDecodeConsoleCatalog(payload, out IReadOnlyList<ConsoleCommandInfo> catalog))
                    {
                        ConsoleCatalogReceived?.Invoke(catalog);
                    }
                    break;
                case MessageType.Notification:
                    if (TryDecodeNotification(payload, out RuntimeNotification notification))
                    {
                        NotificationReceived?.Invoke(notification);
                    }
                    break;
                case MessageType.PickResult:
                    if (TryDecodePickResult(payload, out RuntimePickResult pick))
                    {
                        PickResultReceived?.Invoke(pick);
                    }
                    break;
                case MessageType.TransformChanged:
                    if (TryDecodeTransformChanged(payload, out RuntimeTransformChanged transform))
                    {
                        TransformChangedReceived?.Invoke(transform);
                    }
                    break;
                case MessageType.EditorCommand:
                    // 本文 = UTF-8 のコマンド id そのまま(C++ EditorLink.SendEditorCommand と一致)。
                    if (payload.Length > 0)
                    {
                        EditorCommandReceived?.Invoke(Encoding.UTF8.GetString(payload));
                    }
                    break;
                case MessageType.MeshPreviewReady:
                    // 本文: [u64 sessionId][u64 hwnd](C++ EditorLink.SendMeshPreviewReady と一致)。
                    if (payload.Length >= 16)
                    {
                        MeshPreviewReadyReceived?.Invoke(
                            BinaryPrimitives.ReadUInt64LittleEndian(payload.AsSpan(0, 8)),
                            BinaryPrimitives.ReadUInt64LittleEndian(payload.AsSpan(8, 8)));
                    }
                    break;
            }
        }

        // ギズモ書き戻し本文: [u64 entityId][u8 phase][f32 x10](C++ EditorLink.SendTransformChanged と一致)。
        // 壊れたフレームは false(無害化。接続は維持する)。
        private static bool TryDecodeTransformChanged(byte[] payload, out RuntimeTransformChanged transform)
        {
            transform = default;
            if (payload.Length < 8 + 1 + (10 * 4))
            {
                return false;
            }
            ulong entityId = BinaryPrimitives.ReadUInt64LittleEndian(payload.AsSpan(0, 8));
            var phase = (TransformPhase)payload[8];

            Span<float> values = stackalloc float[10];
            for (int i = 0; i < values.Length; i++)
            {
                values[i] = BinaryPrimitives.ReadSingleLittleEndian(payload.AsSpan(9 + (i * 4), 4));
            }
            transform = new RuntimeTransformChanged(
                entityId, phase,
                values[0], values[1], values[2],
                values[3], values[4], values[5], values[6],
                values[7], values[8], values[9]);
            return true;
        }

        // ピック結果本文: [u64 entityId][u8 modifiers](C++ EditorLink.SendPickResult と一致)。
        // 壊れたフレームは false(無害化。接続は維持する)。
        private static bool TryDecodePickResult(byte[] payload, out RuntimePickResult pick)
        {
            pick = default;
            if (payload.Length < 9)
            {
                return false;
            }
            ulong entityId = BinaryPrimitives.ReadUInt64LittleEndian(payload.AsSpan(0, 8));
            pick = new RuntimePickResult(entityId, payload[8]);
            return true;
        }

        // 通知本文: [u8 severity][message][linkLabel][linkPath](文字列は [i32 len][utf8]。C++ SendNotification と一致)。
        // 壊れた/範囲外のフレームは false(無害化。接続は維持する)。
        private static bool TryDecodeNotification(byte[] payload, out RuntimeNotification notification)
        {
            notification = default;
            if (payload.Length < 1)
            {
                return false;
            }
            int at = 0;
            byte severity = payload[at];
            at += 1;

            if (!TryReadString(payload, ref at, out string message) ||
                !TryReadString(payload, ref at, out string linkLabel) ||
                !TryReadString(payload, ref at, out string linkPath))
            {
                return false;
            }
            notification = new RuntimeNotification(severity, message, linkLabel, linkPath);
            return true;
        }

        // カタログ本文: [i32 count] + 各要素 [u8 kind][u8 type][name][help][value]
        //   kind: 0=コマンド, 1=CVar / 文字列は [i32 len][utf8](C++ EditorLink.BuildConsoleCatalogPayload と一致)。
        // 壊れた/範囲外のフレームは false(無害化。接続は維持する)。
        private static bool TryDecodeConsoleCatalog(byte[] payload, out IReadOnlyList<ConsoleCommandInfo> commands)
        {
            commands = Array.Empty<ConsoleCommandInfo>();
            int at = 0;
            if (payload.Length < 4)
            {
                return false;
            }
            int count = BinaryPrimitives.ReadInt32LittleEndian(payload.AsSpan(at, 4));
            at += 4;
            if (count < 0)
            {
                return false;
            }

            var list = new List<ConsoleCommandInfo>(count);
            for (int i = 0; i < count; i++)
            {
                if (at + 2 > payload.Length)
                {
                    return false;
                }
                bool isCVar = payload[at] == 1;
                byte type = payload[at + 1];
                at += 2;

                if (!TryReadString(payload, ref at, out string name) ||
                    !TryReadString(payload, ref at, out string help) ||
                    !TryReadString(payload, ref at, out string value))
                {
                    return false;
                }
                list.Add(new ConsoleCommandInfo(isCVar, type, name, help, value));
            }

            commands = list;
            return true;
        }

        // [i32 len][utf8] を 1 個読み、at を進める。範囲外なら false。
        private static bool TryReadString(byte[] payload, ref int at, out string value)
        {
            value = string.Empty;
            if (at + 4 > payload.Length)
            {
                return false;
            }
            int len = BinaryPrimitives.ReadInt32LittleEndian(payload.AsSpan(at, 4));
            at += 4;
            if (len < 0 || at + len > payload.Length)
            {
                return false;
            }
            value = Encoding.UTF8.GetString(payload, at, len);
            at += len;
            return true;
        }

        // Log 本文: [u8 verbosity][i32 catLen][cat utf8][i32 msgLen][msg utf8](C++ EditorLink.SendLog と一致)。
        // 壊れた/範囲外のフレームは false(無害化。接続は維持する)。
        private static bool TryDecodeLog(byte[] payload, out RuntimeLogMessage message)
        {
            message = default;
            int at = 0;
            if (payload.Length < 1 + 4)
            {
                return false;
            }
            byte verbosity = payload[at];
            at += 1;

            int catLen = BinaryPrimitives.ReadInt32LittleEndian(payload.AsSpan(at, 4));
            at += 4;
            if (catLen < 0 || at + catLen + 4 > payload.Length)
            {
                return false;
            }
            string category = Encoding.UTF8.GetString(payload, at, catLen);
            at += catLen;

            int msgLen = BinaryPrimitives.ReadInt32LittleEndian(payload.AsSpan(at, 4));
            at += 4;
            if (msgLen < 0 || at + msgLen > payload.Length)
            {
                return false;
            }
            string text = Encoding.UTF8.GetString(payload, at, msgLen);

            message = new RuntimeLogMessage(verbosity, category, text);
            return true;
        }

        /// <summary>Hello を送る(未接続なら何もしない・ベストエフォート)。</summary>
        public Task SendHelloAsync(string text) =>
            SendAsync(MessageType.Hello, Encoding.UTF8.GetBytes(text));

        public Task SendSceneSyncAsync(byte[] payload) =>
            SendAsync(MessageType.SceneSync, payload);

        /// <summary>
        /// ランタイムのコンソールコマンドを実行する(例: "r.DebugView 1")。実行結果はランタイムの
        /// ログ転送(<see cref="LogReceived"/>)経由で Output Log に届く。未接続なら何もしない。
        /// </summary>
        public Task SendConsoleCommandAsync(string commandLine) =>
            SendAsync(MessageType.ConsoleCommand, Encoding.UTF8.GetBytes(commandLine));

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
            var payload = new byte[32];
            BinaryPrimitives.WriteUInt64LittleEndian(payload.AsSpan(0, 8), sessionId);
            BinaryPrimitives.WriteUInt64LittleEndian(payload.AsSpan(8, 8), requestId);
            BinaryPrimitives.WriteUInt64LittleEndian(payload.AsSpan(16, 8), guidLow);
            BinaryPrimitives.WriteUInt64LittleEndian(payload.AsSpan(24, 8), guidHigh);
            return SendAsync(MessageType.OpenMeshPreview, payload);
        }

        /// <summary>アセットプレビュー窓を閉じる(ランタイム側は非表示=窓/スワップチェーン保持)。</summary>
        public Task SendCloseMeshPreviewAsync(ulong sessionId)
        {
            var payload = new byte[8];
            BinaryPrimitives.WriteUInt64LittleEndian(payload.AsSpan(0, 8), sessionId);
            return SendAsync(MessageType.CloseMeshPreview, payload);
        }

        public Task SendSetSelectionAsync(IReadOnlyList<ulong> entityIds)
        {
            var payload = new byte[4 + entityIds.Count * 8];
            BinaryPrimitives.WriteInt32LittleEndian(payload.AsSpan(0, 4), entityIds.Count);
            for (int i = 0; i < entityIds.Count; i++)
            {
                BinaryPrimitives.WriteUInt64LittleEndian(payload.AsSpan(4 + i * 8, 8), entityIds[i]);
            }
            return SendAsync(MessageType.SetSelection, payload);
        }

        private async Task SendAsync(MessageType type, byte[] payload)
        {
            NetworkStream? stream = _stream;
            if (stream == null)
            {
                return;
            }

            var frame = new byte[8 + payload.Length];
            BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(0, 4), payload.Length);
            BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(4, 4), (int)type);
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
