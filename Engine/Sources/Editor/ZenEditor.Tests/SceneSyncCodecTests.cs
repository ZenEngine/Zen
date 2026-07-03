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
        }

        [Fact]
        public void FrameLength_RoundTrips()
        {
            Span<byte> buffer = stackalloc byte[4];
            SceneSyncCodec.WriteFrameLength(buffer, 123456);
            Assert.Equal(123456, SceneSyncCodec.ReadFrameLength(buffer));
        }
    }
}
