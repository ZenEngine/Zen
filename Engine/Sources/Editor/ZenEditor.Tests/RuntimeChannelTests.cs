using System;
using System.Buffers.Binary;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Ipc;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 生 TCP チャネルの hello world 往復(ランタイム役= TcpClient がフレームを送る)。
    /// フレーム: [int32 payloadLen][int32 msgType][payload](LE)。
    /// </summary>
    public class RuntimeChannelTests
    {
        [Fact]
        public async Task Hello_RoundTrips_OverRawTcp()
        {
            await using var channel = new RuntimeChannel { Port = 0 }; // OS 任せの空きポート
            var received = new TaskCompletionSource<string>(TaskCreationOptions.RunContinuationsAsynchronously);
            channel.HelloReceived += text => received.TrySetResult(text);
            channel.Start();

            int port = channel.BoundPort;
            Assert.NotEqual(0, port);

            // ランタイム役: 接続して Hello フレームを送る。
            using var client = new TcpClient();
            await client.ConnectAsync(IPAddress.Loopback, port);
            await SendHelloAsync(client.GetStream(), "hello world from runtime");

            string got = await received.Task.WaitAsync(TimeSpan.FromSeconds(5));
            Assert.Equal("hello world from runtime", got);
        }

        private static async Task SendHelloAsync(NetworkStream stream, string text)
        {
            byte[] payload = Encoding.UTF8.GetBytes(text);
            var frame = new byte[8 + payload.Length];
            BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(0, 4), payload.Length);
            BinaryPrimitives.WriteInt32LittleEndian(frame.AsSpan(4, 4), (int)RuntimeChannel.MessageType.Hello);
            payload.CopyTo(frame.AsSpan(8));
            await stream.WriteAsync(frame);
            await stream.FlushAsync();
        }
    }
}
