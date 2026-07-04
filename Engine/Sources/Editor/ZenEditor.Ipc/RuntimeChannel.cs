using System.Buffers.Binary;
using System.Net;
using System.Net.Sockets;
using System.Text;

namespace ZenEditor.Ipc
{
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
        }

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
            }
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
