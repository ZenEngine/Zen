using System;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Sync;
using Xunit;

namespace ZenEditor.Tests
{
    public class SceneSyncCodecTests
    {
        private static void RoundTrip(SceneSyncMessage message)
        {
            byte[] payload = SceneSyncCodec.Encode(message);
            SceneSyncMessage back = SceneSyncCodec.Decode(payload);
            Assert.Equal(message, back);
        }

        [Fact]
        public void RoundTrips_AllMessageTypes()
        {
            var stamp = new ChangeStamp(Guid.NewGuid(), 42, ChangeOrigin.Runtime);
            RoundTrip(new BeginLoadLevel(stamp, new AssetId(7, 9)));
            RoundTrip(new EndLoadLevel(stamp));
            RoundTrip(new SpawnEntity(stamp, new EntityId(5), new EntityId(3), 2, "Name with Japanese \u65e5\u672c\u8a9e"));
            RoundTrip(new DestroyEntity(stamp, new EntityId(5)));
            RoundTrip(new RenameEntityMsg(stamp, new EntityId(5), "x"));
            RoundTrip(new ReparentEntityMsg(stamp, new EntityId(5), new EntityId(3), 1));
            RoundTrip(new DetachComponentMsg(stamp, new EntityId(5), "StaticMeshComponent"));
        }

        [Fact]
        public void FrameLength_RoundTrips()
        {
            Span<byte> buffer = stackalloc byte[4];
            SceneSyncCodec.WriteFrameLength(buffer, 123456);
            Assert.Equal(123456, SceneSyncCodec.ReadFrameLength(buffer));
        }

        [Fact]
        public void RoundTrips_AttachComponent()
        {
            // record の byte[] は参照等値なのでフィールド個別に比較する。
            var stamp = new ChangeStamp(Guid.NewGuid(), 1, ChangeOrigin.Editor);
            byte[] blob = { 0x5A, 0x54, 0x42, 0x53, 1, 2, 3 };
            byte[] payload = SceneSyncCodec.Encode(new AttachComponentMsg(stamp, new EntityId(7), "StaticMeshComponent", blob));
            var back = (AttachComponentMsg)SceneSyncCodec.Decode(payload);
            Assert.Equal(stamp, back.Stamp);
            Assert.Equal(new EntityId(7), back.Id);
            Assert.Equal("StaticMeshComponent", back.ComponentTypeName);
            Assert.Equal(blob, back.Fields);
        }

        [Fact]
        public void RoundTrips_RegisterAssetPath()
        {
            var stamp = new ChangeStamp(Guid.NewGuid(), 2, ChangeOrigin.Editor);
            RoundTrip(new RegisterAssetPathMsg(stamp, new AssetId(0x1122334455667788UL, 0x99AABBCCDDEEFF00UL),
                "E:/Zen/Samples/Sandbox/Assets/Sponza/Sponza.znasset"));
        }
    }
}
