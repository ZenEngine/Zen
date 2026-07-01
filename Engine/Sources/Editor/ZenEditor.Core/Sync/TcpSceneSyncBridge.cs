using System;
using System.Net.Sockets;
using System.Threading;
using System.Threading.Tasks;

namespace ZenEditor.Core.Sync
{
    /// <summary>
    /// 自前 TCP による <see cref="ISceneSyncBridge"/>。フレーム = [int32 LE length][payload(<see cref="SceneSyncCodec"/>)]。
    /// 送信はロック下で同期書き込み、受信は背景ループで読み、<see cref="ISceneSyncBridge.Received"/> を
    /// 構築時の <see cref="SynchronizationContext"/>(= UI スレッド)へマーシャリングして発火する
    /// (未設定=テスト/コンソールでは受信スレッドで直接)。Editor は client、Runtime(C++)は server を想定。
    /// </summary>
    public sealed class TcpSceneSyncBridge : ISceneSyncBridge, IDisposable
    {
        private const int MaxFrameBytes = 16 * 1024 * 1024; // 異常な length での過大確保を防ぐ上限

        private readonly TcpClient _client;
        private readonly NetworkStream _stream;
        private readonly SynchronizationContext? _context;
        private readonly object _writeLock = new();
        private readonly CancellationTokenSource _cts = new();
        private Task? _receiveLoop;
        private int _disposed;

        public event Action<SceneSyncMessage>? Received;

        private TcpSceneSyncBridge(TcpClient client)
        {
            _client = client;
            _client.NoDelay = true; // 編集差分は小さく低遅延が要る
            _stream = client.GetStream();
            _context = SynchronizationContext.Current;
        }

        /// <summary>Runtime(host:port)へ接続する(Editor 側 = client)。</summary>
        public static async Task<TcpSceneSyncBridge> ConnectAsync(string host, int port, CancellationToken cancellationToken = default)
        {
            var client = new TcpClient();
            await client.ConnectAsync(host, port, cancellationToken).ConfigureAwait(false);
            var bridge = new TcpSceneSyncBridge(client);
            bridge.Start();
            return bridge;
        }

        /// <summary>受理済み接続から作る(Runtime/サーバ側 = listener.AcceptTcpClient の戻り)。</summary>
        public static TcpSceneSyncBridge FromAccepted(TcpClient acceptedClient)
        {
            var bridge = new TcpSceneSyncBridge(acceptedClient);
            bridge.Start();
            return bridge;
        }

        private void Start() => _receiveLoop = Task.Run(() => ReceiveLoopAsync(_cts.Token));

        public void Send(SceneSyncMessage message)
        {
            byte[] payload = SceneSyncCodec.Encode(message);
            byte[] header = new byte[4];
            SceneSyncCodec.WriteFrameLength(header, payload.Length);
            lock (_writeLock)
            {
                _stream.Write(header, 0, header.Length);
                _stream.Write(payload, 0, payload.Length);
                _stream.Flush();
            }
        }

        private async Task ReceiveLoopAsync(CancellationToken cancellationToken)
        {
            var lengthBuffer = new byte[4];
            try
            {
                while (!cancellationToken.IsCancellationRequested)
                {
                    if (!await ReadExactAsync(lengthBuffer, cancellationToken).ConfigureAwait(false))
                    {
                        break; // 相手が閉じた
                    }
                    int length = SceneSyncCodec.ReadFrameLength(lengthBuffer);
                    if (length <= 0 || length > MaxFrameBytes)
                    {
                        break; // 破損/異常フレーム
                    }
                    var payload = new byte[length];
                    if (!await ReadExactAsync(payload, cancellationToken).ConfigureAwait(false))
                    {
                        break;
                    }
                    Dispatch(SceneSyncCodec.Decode(payload));
                }
            }
            catch (Exception) when (cancellationToken.IsCancellationRequested || _disposed != 0)
            {
                // 破棄に伴うクローズ。正常終了扱い。
            }
            catch (Exception)
            {
                // ソケットエラー(相手切断等)。受信ループを終える。
            }
        }

        private async Task<bool> ReadExactAsync(byte[] buffer, CancellationToken cancellationToken)
        {
            int read = 0;
            while (read < buffer.Length)
            {
                int n = await _stream.ReadAsync(buffer.AsMemory(read), cancellationToken).ConfigureAwait(false);
                if (n == 0)
                {
                    return false; // 接続クローズ
                }
                read += n;
            }
            return true;
        }

        private void Dispatch(SceneSyncMessage message)
        {
            Action<SceneSyncMessage>? handler = Received;
            if (handler == null)
            {
                return;
            }
            if (_context != null)
            {
                _context.Post(_ => handler(message), null); // UI スレッドで適用(document はスレッド親和)
            }
            else
            {
                handler(message);
            }
        }

        public void Dispose()
        {
            if (Interlocked.Exchange(ref _disposed, 1) != 0)
            {
                return;
            }
            _cts.Cancel();
            try { _stream.Dispose(); } catch { /* best effort */ }
            try { _client.Dispose(); } catch { /* best effort */ }
            _cts.Dispose();
        }
    }
}
