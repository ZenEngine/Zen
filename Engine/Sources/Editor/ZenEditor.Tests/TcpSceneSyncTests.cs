using System;
using System.Diagnostics;
using System.Net;
using System.Net.Sockets;
using System.Threading.Tasks;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using Xunit;

namespace ZenEditor.Tests
{
    public class TcpSceneSyncTests
    {
        private static void RoundTrip(SceneSyncMessage message)
        {
            byte[] payload = SceneSyncCodec.Encode(message);
            SceneSyncMessage back = SceneSyncCodec.Decode(payload);
            Assert.Equal(message, back); // records = 値等価
        }

        [Fact]
        public void Codec_RoundTrips_AllMessageTypes()
        {
            var stamp = new ChangeStamp(Guid.NewGuid(), 42, ChangeOrigin.Runtime);
            RoundTrip(new BeginLoadLevel(stamp, new AssetId(7, 9)));
            RoundTrip(new EndLoadLevel(stamp));
            RoundTrip(new SpawnEntity(stamp, new EntityId(5), new EntityId(3), 2, "名前 with 日本語")); // UTF-8 マルチバイト
            RoundTrip(new DestroyEntity(stamp, new EntityId(5)));
            RoundTrip(new RenameEntityMsg(stamp, new EntityId(5), "x"));
            RoundTrip(new ReparentEntityMsg(stamp, new EntityId(5), new EntityId(3), 1));
        }

        [Fact]
        public void Codec_FrameLength_RoundTrips()
        {
            Span<byte> buf = stackalloc byte[4];
            SceneSyncCodec.WriteFrameLength(buf, 123456);
            Assert.Equal(123456, SceneSyncCodec.ReadFrameLength(buf));
        }

        private static async Task WaitUntil(Func<bool> condition, int timeoutMs)
        {
            var sw = Stopwatch.StartNew();
            while (!condition())
            {
                if (sw.ElapsedMilliseconds > timeoutMs)
                {
                    throw new TimeoutException("condition not met within timeout");
                }
                await Task.Delay(15);
            }
        }

        [Fact]
        public async Task Tcp_Loopback_EditorEdits_ReachRuntimeReplica()
        {
            var listener = new TcpListener(IPAddress.Loopback, 0);
            listener.Start();
            int port = ((IPEndPoint)listener.LocalEndpoint).Port;

            Task<TcpClient> acceptTask = listener.AcceptTcpClientAsync();
            using var editorBridge = await TcpSceneSyncBridge.ConnectAsync("127.0.0.1", port);
            using var runtimeBridge = TcpSceneSyncBridge.FromAccepted(await acceptTask);
            listener.Stop();

            using var sync = new SceneSyncService(editorBridge);
            using var replica = new RuntimeSceneReplica(runtimeBridge);

            var doc = new WorldDocument(new WorldAsset { Name = "L" }, new UndoService());
            EntityId id = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(id, EntityId.None, 0, "A"));

            sync.Attach(doc); // 初期スナップショットを実 TCP で送る

            await WaitUntil(() => replica.Count == 1, 5000);
            Assert.True(replica.TryGet(id, out ReplicaEntity re));
            Assert.Equal("A", re.Name);

            // 編集差分も TCP 越しに届く。
            doc.ApplyLocalChange(new RenameEntity(id, "B"));
            await WaitUntil(() => replica.TryGet(id, out ReplicaEntity x) && x.Name == "B", 5000);
        }
    }
}
