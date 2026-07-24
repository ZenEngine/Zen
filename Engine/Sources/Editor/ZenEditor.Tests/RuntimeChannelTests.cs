using System;
using System.Buffers.Binary;
using System.Net;
using System.Net.Sockets;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Ipc;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 生 TCP チャネルのトランスポート層(フレーミング+登録制ディスパッチ)の単体検証。
    /// フレーム: [int32 payloadLen][int32 typeKey][payload](LE)。
    ///
    /// メッセージ本文の符号化そのものは C++ 側と対でしか意味を持たない(生成 Writer/Reader が
    /// 同じ schema から出る)ため、往復の実証は実ランタイム相手の E2E で行う。ここでは
    /// 「接続を検出できるか」と「未知/壊れたフレームで受信ループが死なないか」を見る。
    /// </summary>
    public class RuntimeChannelTests
    {
        [Fact]
        public async Task DetectsRuntimeConnection()
        {
            await using var channel = new RuntimeChannel { Port = 0 }; // OS 任せの空きポート
            var connected = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            channel.RuntimeConnected += () => connected.TrySetResult();
            channel.Start();

            int port = channel.BoundPort;
            Assert.NotEqual(0, port);

            using var client = new TcpClient();
            await client.ConnectAsync(IPAddress.Loopback, port);

            await connected.Task.WaitAsync(TimeSpan.FromSeconds(5));
        }

        [Fact]
        public async Task IgnoresUnknownTypeKey_AndKeepsReading()
        {
            await using var channel = new RuntimeChannel { Port = 0 };
            var connected = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            channel.RuntimeConnected += () => connected.TrySetResult();
            channel.Start();

            using var client = new TcpClient();
            await client.ConnectAsync(IPAddress.Loopback, channel.BoundPort);
            await connected.Task.WaitAsync(TimeSpan.FromSeconds(5));

            NetworkStream stream = client.GetStream();
            // 受け手のいない typeKey(プラグイン未導入 / 送り手が新しい)と、ZPRB として壊れた本文。
            await SendFrameAsync(stream, typeKey: 0xDEADBEEF, payload: new byte[] { 1, 2, 3 });
            await SendFrameAsync(stream, typeKey: 0, payload: Array.Empty<byte>());

            // 受信ループが生きていれば接続は維持されたまま(切断されると次の書き込みが落ちる)。
            await SendFrameAsync(stream, typeKey: 0xDEADBEEF, payload: new byte[] { 9 });
            Assert.True(client.Connected);
        }

        private static async Task SendFrameAsync(NetworkStream stream, uint typeKey, byte[] payload)
        {
            var frame = new byte[8 + payload.Length];
            BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(0, 4), payload.Length);
            BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(4, 4), unchecked((int)typeKey));
            payload.CopyTo(frame.AsSpan(8));
            await stream.WriteAsync(frame);
            await stream.FlushAsync();
        }
    }
}
