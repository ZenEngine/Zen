using System;
using System.Buffers.Binary;
using System.Linq;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Generated.Cpp;
using ZenEditor.Ipc;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 生 TCP チャネルのトランスポート層(フレーミング+身元確認+登録制ディスパッチ)の単体検証。
    /// フレーム: [int32 payloadLen][int32 typeKey][payload](LE)。最初の 1 通は TargetHello
    /// (Docs/Design/RuntimeTargets.md §5)。
    ///
    /// 「混線しない」ことの固定: 接続の身元は LaunchId だけで決まり、編集ビューポート用の登録(On)は
    /// 編集ビューポートからしか受けない。操作対象は自分が起動したゲームだけ自動で選び、落ちても切り替えない。
    /// </summary>
    public class RuntimeChannelTests
    {
        private static readonly TimeSpan Timeout = TimeSpan.FromSeconds(5);

        [Fact]
        public async Task EditorViewportLaunch_BecomesTheFixedConnection()
        {
            await using var channel = new RuntimeChannel(); // 既定 = OS 任せの空きポート
            var connected = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            channel.RuntimeConnected += () => connected.TrySetResult();
            Assert.True(channel.Start());
            Assert.NotEqual(0, channel.BoundPort);

            string launchId = channel.RegisterEditorViewportLaunch();
            using TcpClient client = await ConnectAsync(channel, launchId, purpose: 1);

            await connected.Task.WaitAsync(Timeout);
            RuntimeTarget? viewport = channel.EditorViewportTarget;
            Assert.NotNull(viewport);
            Assert.True(viewport!.IsEditorViewport);
            Assert.True(viewport.LaunchedByThisEditor);
            Assert.Equal("Editor", viewport.DisplayName);
            Assert.Null(channel.ActiveTarget);                  // 既定の操作対象 = 編集ビューポート
            Assert.Same(viewport, channel.OperationTarget);
            Assert.Equal(1, channel.ConnectionEpoch);
        }

        [Fact]
        public async Task UnknownLaunch_IsACandidate_NotTheFixedConnection()
        {
            await using var channel = new RuntimeChannel();
            bool viewportConnected = false;
            channel.RuntimeConnected += () => viewportConnected = true;
            channel.Start();
            channel.RegisterEditorViewportLaunch();

            // 別のエディタが起動したランタイム / 手動起動(LaunchId が自分の発行値でない)。
            using TcpClient client = await ConnectAsync(channel, "someone-elses-launch", purpose: 1, name: "Other");
            RuntimeTarget other = await WaitForTargetAsync(channel, t => t.InstanceName == "Other");

            Assert.False(viewportConnected);
            Assert.False(other.IsEditorViewport);
            Assert.False(other.LaunchedByThisEditor);
            Assert.Null(channel.EditorViewportTarget);
            Assert.Null(channel.ActiveTarget); // 自分が起動したものでなければ勝手に選ばない
        }

        [Fact]
        public async Task OwnGameLaunch_IsSelected_AndOnlyTargetHandlersSeeIt()
        {
            await using var channel = new RuntimeChannel();
            channel.Start();
            string viewportLaunch = channel.RegisterEditorViewportLaunch();
            string gameLaunch = channel.RegisterGameLaunch("Standalone");

            int fixedHandlerCalls = 0;
            var fromTarget = new TaskCompletionSource<RuntimeTarget>(TaskCreationOptions.RunContinuationsAsynchronously);
            channel.On<TargetHelloMsgReader>(_ => fixedHandlerCalls++);
            channel.OnTarget<TargetHelloMsgReader>((target, _) =>
            {
                if (!target.IsEditorViewport)
                {
                    fromTarget.TrySetResult(target);
                }
            });

            using TcpClient game = await ConnectAsync(channel, gameLaunch, purpose: 2);
            RuntimeTarget selected = await WaitForTargetAsync(channel, t => t.LaunchId == gameLaunch);
            await WaitUntilAsync(() => channel.ActiveTarget != null);

            Assert.Same(selected, channel.ActiveTarget);
            Assert.Same(selected, channel.OperationTarget);
            Assert.Equal("Standalone", selected.DisplayName); // 枠の名前で出る
            Assert.True(selected.LaunchedByThisEditor);

            // ゲームから届いたメッセージは OnTarget だけが受ける(編集中のレベル向けの On には混ぜない)。
            await SendFrameAsync(game.GetStream(), TargetHelloMsgReader.TypeKey, BuildHello("x", 2, "", 1));
            Assert.Same(selected, await fromTarget.Task.WaitAsync(Timeout));
            Assert.Equal(0, fixedHandlerCalls);

            // 編集ビューポートが後から繋がっても、選ばれている操作対象は変わらない。
            using TcpClient viewport = await ConnectAsync(channel, viewportLaunch, purpose: 1);
            await WaitUntilAsync(() => channel.EditorViewportTarget != null);
            Assert.Same(selected, channel.ActiveTarget);
        }

        [Fact]
        public async Task ActiveTargetThatDrops_StaysSelectedAsDisconnected()
        {
            await using var channel = new RuntimeChannel();
            channel.Start();
            string gameLaunch = channel.RegisterGameLaunch("Client1");

            TcpClient game = await ConnectAsync(channel, gameLaunch, purpose: 2);
            RuntimeTarget selected = await WaitForTargetAsync(channel, t => t.LaunchId == gameLaunch);
            await WaitUntilAsync(() => channel.ActiveTarget != null);

            game.Dispose();
            await WaitUntilAsync(() => !selected.IsConnected);

            // 別の候補へ勝手に切り替えない。切断のまま一覧に残り、送信は何もしない。
            Assert.Same(selected, channel.ActiveTarget);
            Assert.Contains(selected, channel.Targets);
            await channel.SendConsoleCommandAsync(channel.ActiveTarget, "stat fps"); // 例外にならない

            // ユーザーが選び直したら、切断済みの旧選択は一覧から消える。
            channel.SetActiveTarget(null);
            Assert.DoesNotContain(selected, channel.Targets);
        }

        [Fact]
        public async Task ConnectionWithoutHello_IsRejected()
        {
            await using var channel = new RuntimeChannel();
            var rejected = new TaskCompletionSource<string>(TaskCreationOptions.RunContinuationsAsynchronously);
            channel.FrameRejected += reason => rejected.TrySetResult(reason);
            channel.Start();
            channel.RegisterEditorViewportLaunch();

            using var client = new TcpClient();
            await client.ConnectAsync(IPAddress.Loopback, channel.BoundPort);
            await SendFrameAsync(client.GetStream(), typeKey: 0xDEADBEEF, payload: new byte[] { 1, 2, 3 });

            Assert.Contains("TargetHello", await rejected.Task.WaitAsync(Timeout));
            Assert.Empty(channel.Targets);
            Assert.Null(channel.EditorViewportTarget);
        }

        [Fact]
        public async Task IgnoresUnknownTypeKey_AndKeepsReading()
        {
            await using var channel = new RuntimeChannel();
            var connected = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
            channel.RuntimeConnected += () => connected.TrySetResult();
            channel.Start();

            using TcpClient client = await ConnectAsync(channel, channel.RegisterEditorViewportLaunch(), purpose: 1);
            await connected.Task.WaitAsync(Timeout);

            NetworkStream stream = client.GetStream();
            // 受け手のいない typeKey(プラグイン未導入 / 送り手が新しい)と、ZPRB として壊れた本文。
            await SendFrameAsync(stream, typeKey: 0xDEADBEEF, payload: new byte[] { 1, 2, 3 });
            await SendFrameAsync(stream, typeKey: 0, payload: Array.Empty<byte>());

            // 受信ループが生きていれば接続は維持されたまま(切断されると次の書き込みが落ちる)。
            await SendFrameAsync(stream, typeKey: 0xDEADBEEF, payload: new byte[] { 9 });
            Assert.True(client.Connected);
            Assert.True(channel.EditorViewportTarget!.IsConnected);
        }

        //--- ランタイム役 ---

        private static async Task<TcpClient> ConnectAsync(
            RuntimeChannel channel, string launchId, byte purpose, string name = "")
        {
            var client = new TcpClient();
            await client.ConnectAsync(IPAddress.Loopback, channel.BoundPort);
            await SendFrameAsync(client.GetStream(), TargetHelloMsgReader.TypeKey,
                BuildHello(launchId, purpose, name, processId: 1234));
            return client;
        }

        /// <summary>
        /// C++ の ProductBlobBuilder&lt;TargetHelloMsg&gt; と同じ blob を組む(ヘッダ 16B + root 40B + 文字列)。
        /// root の配置は EditorLinkMessages.h の宣言順(StringRef=8B {offset,len}・u8 は 4B 境界へ)。
        /// 宣言が変わるとここが TryRead false になる = テストが落ちて気づける。
        /// </summary>
        private static byte[] BuildHello(string launchId, byte purpose, string name, uint processId)
        {
            const int RootSize = 40;
            byte[] instance = Encoding.UTF8.GetBytes("test-instance");
            byte[] launch = Encoding.UTF8.GetBytes(launchId);
            byte[] instanceName = Encoding.UTF8.GetBytes(name);
            byte[] project = Encoding.UTF8.GetBytes("E:/Project");
            int total = 16 + RootSize + instance.Length + launch.Length + instanceName.Length + project.Length;
            var blob = new byte[total];
            BinaryPrimitives.WriteUInt32LittleEndian(blob.AsSpan(0), 0x42525A50u); // 'ZPRB'
            BinaryPrimitives.WriteUInt32LittleEndian(blob.AsSpan(4), TargetHelloMsgReader.ProductVersion);
            BinaryPrimitives.WriteUInt32LittleEndian(blob.AsSpan(8), RootSize);
            BinaryPrimitives.WriteUInt32LittleEndian(blob.AsSpan(12), (uint)total);
            const int Root = 16;
            int tail = Root + RootSize;
            void String(int offset, byte[] bytes)
            {
                BinaryPrimitives.WriteUInt32LittleEndian(blob.AsSpan(Root + offset), (uint)tail);
                BinaryPrimitives.WriteUInt32LittleEndian(blob.AsSpan(Root + offset + 4), (uint)bytes.Length);
                bytes.CopyTo(blob, tail);
                tail += bytes.Length;
            }
            String(0, instance);
            String(8, launch);
            blob[Root + 16] = purpose;
            String(20, instanceName);
            BinaryPrimitives.WriteUInt32LittleEndian(blob.AsSpan(Root + 28), processId);
            String(32, project);
            return blob;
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

        private static async Task<RuntimeTarget> WaitForTargetAsync(RuntimeChannel channel, Func<RuntimeTarget, bool> match)
        {
            RuntimeTarget? found = null;
            await WaitUntilAsync(() => (found = channel.Targets.FirstOrDefault(match)) != null);
            return found!;
        }

        private static async Task WaitUntilAsync(Func<bool> condition)
        {
            DateTime deadline = DateTime.UtcNow + Timeout;
            while (!condition())
            {
                if (DateTime.UtcNow > deadline)
                {
                    throw new TimeoutException("condition was not met in time");
                }
                await Task.Delay(10);
            }
        }
    }
}
