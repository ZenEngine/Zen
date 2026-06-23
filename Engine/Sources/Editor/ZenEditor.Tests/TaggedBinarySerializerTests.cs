using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    public class TaggedBinarySerializerTests
    {
        [Fact]
        public void SerializeDeserialize_RoundTripsTaggedObject()
        {
            var serializer = new TaggedBinarySerializer();
            var source = new ParentAsset
            {
                Name = "Hero",
                Count = 3,
                Child = new ChildAsset { Enabled = true, Weight = 2.5f },
                Tags = new List<string> { "A", "B" },
            };

            byte[] bytes = serializer.Serialize(source);
            ParentAsset restored = serializer.Deserialize<ParentAsset>(bytes);

            Assert.Equal("Hero", restored.Name);
            Assert.Equal(3, restored.Count);
            Assert.NotNull(restored.Child);
            Assert.True(restored.Child.Enabled);
            Assert.Equal(2.5f, restored.Child.Weight);
            Assert.Equal(new[] { "A", "B" }, restored.Tags);
        }

        [Fact]
        public void Deserialize_AppliesDiffToExistingInstance()
        {
            var serializer = new TaggedBinarySerializer();
            var baseline = new ParentAsset();
            var changed = new ParentAsset { Name = "Changed" };
            byte[] diff = serializer.Serialize(changed, baseline);

            var target = new ParentAsset
            {
                Count = 99,
                Child = new ChildAsset { Enabled = true, Weight = 4 },
            };
            serializer.Deserialize(diff, target);

            Assert.Equal("Changed", target.Name);
            Assert.Equal(99, target.Count);
            Assert.True(target.Child.Enabled);
            Assert.Equal(4, target.Child.Weight);
        }

        [Fact]
        public void Serialize_OmitsBulkDataMembers()
        {
            var serializer = new TaggedBinarySerializer();
            var source = new ParentAsset { Pixels = new AssetBulkData(new byte[] { 1, 2, 3 }) };

            ParentAsset restored = serializer.Deserialize<ParentAsset>(serializer.Serialize(source));

            // AssetBulkData は payload から自動除外される(bulk は別経路)。
            Assert.Null(restored.Pixels);
        }

        [Fact]
        public void Deserialize_SkipsUnknownFields()
        {
            var serializer = new TaggedBinarySerializer();
            byte[] bytes = serializer.Serialize(new SchemaV2 { Keep = 7, Removed = "gone", Added = true });

            // 旧スキーマ(Added 無し)へ読み込む → 未知フィールドは長さで skip、既知は復元。
            SchemaV1 v1 = serializer.Deserialize<SchemaV1>(bytes);
            Assert.Equal(7, v1.Keep);
            Assert.Equal("gone", v1.Removed);
        }

        [Fact]
        public void DefaultObject_SerializesTinier_ThanPopulated()
        {
            var serializer = new TaggedBinarySerializer();
            int empty = serializer.Serialize(new SchemaV1()).Length;
            int full = serializer.Serialize(new SchemaV1 { Keep = 123456, Removed = "hello world" }).Length;
            Assert.True(empty < full); // 既定値差分で空オブジェクトは小さい
        }

        private sealed class SchemaV1
        {
            public int Keep { get; set; }
            public string Removed { get; set; } = string.Empty;
        }

        private sealed class SchemaV2
        {
            public int Keep { get; set; }
            public string Removed { get; set; } = string.Empty;
            public bool Added { get; set; }
        }

        private sealed class ParentAsset
        {
            public string Name { get; set; } = string.Empty;
            public int Count { get; set; }
            public ChildAsset Child { get; set; } = new();
            public List<string> Tags { get; set; } = new();

            public AssetBulkData? Pixels { get; set; }
        }

        private sealed class ChildAsset
        {
            public bool Enabled { get; set; }
            public float Weight { get; set; }
        }
    }
}
