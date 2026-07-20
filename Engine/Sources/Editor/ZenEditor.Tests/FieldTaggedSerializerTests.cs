using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Tests
{
    /// <summary>
    /// AssetSystemV2 N1: FieldId タグ付き source codec の検証。
    /// wire キー = FieldId(rename 耐性)/ 未知フィールド保持(前方互換)/ 決定性。
    /// </summary>
    public class FieldTaggedSerializerTests
    {
        private enum TestKind { None = 0, Alpha = 3, Beta = -2 }

        private sealed class Inner
        {
            [ZnProperty] public int Depth { get; set; }
            [ZnProperty] public string Label { get; set; } = string.Empty;
        }

        private sealed class AllKinds
        {
            [ZnProperty] public bool Flag { get; set; }
            [ZnProperty] public int Signed { get; set; }
            [ZnProperty] public ulong Unsigned { get; set; }
            [ZnProperty] public float Single { get; set; }
            [ZnProperty] public double Double { get; set; }
            [ZnProperty] public string Text { get; set; } = string.Empty;
            [ZnProperty] public TestKind Kind { get; set; }
            [ZnProperty] public Inner Nested { get; set; } = new();
            [ZnProperty] public List<int> Numbers { get; set; } = new();
            [ZnProperty] public string[] Names { get; set; } = Array.Empty<string>();
            [ZnProperty] public AssetId Reference { get; set; } // adapter 経由(外部型)
            [ZnProperty] public int? MaybeNumber { get; set; }
            [ZnProperty] public byte[] Blob { get; set; } = Array.Empty<byte>(); // 不透明ブロブ(拡張データ)
        }

        [Fact]
        public void Roundtrip_PreservesAllKinds()
        {
            var serializer = new FieldTaggedSerializer();
            var value = new AllKinds
            {
                Flag = true,
                Signed = -1234,
                Unsigned = 0xDEADBEEFUL,
                Single = 1.5f,
                Double = -2.25,
                Text = "こんにちは",
                Kind = TestKind.Beta,
                Nested = new Inner { Depth = 7, Label = "nested" },
                Numbers = new List<int> { 1, -2, 3 },
                Names = new[] { "a", "b" },
                Reference = new AssetId(0x1122, 0x3344),
                MaybeNumber = 42,
                Blob = new byte[] { 0xDE, 0xAD, 0xBE, 0xEF },
            };

            AllKinds restored = serializer.Deserialize<AllKinds>(serializer.Serialize(value));

            Assert.True(restored.Flag);
            Assert.Equal(-1234, restored.Signed);
            Assert.Equal(0xDEADBEEFUL, restored.Unsigned);
            Assert.Equal(1.5f, restored.Single);
            Assert.Equal(-2.25, restored.Double);
            Assert.Equal("こんにちは", restored.Text);
            Assert.Equal(TestKind.Beta, restored.Kind);
            Assert.Equal(7, restored.Nested.Depth);
            Assert.Equal("nested", restored.Nested.Label);
            Assert.Equal(new List<int> { 1, -2, 3 }, restored.Numbers);
            Assert.Equal(new[] { "a", "b" }, restored.Names);
            Assert.Equal(new AssetId(0x1122, 0x3344), restored.Reference);
            Assert.Equal(42, restored.MaybeNumber);
            Assert.Equal(new byte[] { 0xDE, 0xAD, 0xBE, 0xEF }, restored.Blob);
        }

        //--- v2: wire キーは名前。リネームは wire 破壊(値は未知フィールドとして保持され、既定のまま)。 ---

        private sealed class BeforeRename
        {
            [ZnProperty] public int Health { get; set; }
            [ZnProperty] public string DisplayName { get; set; } = string.Empty;
        }

        private sealed class AfterRename
        {
            [ZnProperty] public int HitPoints { get; set; }        // Health → HitPoints
            [ZnProperty] public string Title { get; set; } = string.Empty; // DisplayName → Title
        }

        [Fact]
        public void Rename_BreaksWire_ValuesStayDefault()
        {
            var serializer = new FieldTaggedSerializer();
            byte[] bytes = serializer.Serialize(new BeforeRename { Health = 99, DisplayName = "hero" });

            AfterRename renamed = serializer.Deserialize<AfterRename>(bytes);
            Assert.Equal(0, renamed.HitPoints);          // 旧名 "Health" は未知フィールド
            Assert.Equal(string.Empty, renamed.Title);   // 旧名 "DisplayName" も同様
            Assert.Equal(2, FieldTaggedSerializer.UnknownFieldCount(renamed)); // 保持される(再保存で残る)
        }

        //--- 未知フィールド保持: 古いスキーマで読んで再保存しても新フィールドを落とさない。 ---

        private sealed class SchemaV1
        {
            [ZnProperty] public int Kept { get; set; }
        }

        private sealed class SchemaV2
        {
            [ZnProperty] public int Kept { get; set; }
            [ZnProperty] public string Added { get; set; } = string.Empty;
            [ZnProperty] public Inner AddedNested { get; set; } = new();
        }

        [Fact]
        public void UnknownFields_ArePreservedThroughOldSchemaResave()
        {
            var serializer = new FieldTaggedSerializer();
            byte[] v2Bytes = serializer.Serialize(new SchemaV2
            {
                Kept = 5,
                Added = "future data",
                AddedNested = new Inner { Depth = 9, Label = "deep" },
            });

            // 古いエディタ(V1 スキーマ)で開く: 未知フィールド 2 件は skip かつ保持。
            SchemaV1 opened = serializer.Deserialize<SchemaV1>(v2Bytes);
            Assert.Equal(5, opened.Kept);
            Assert.Equal(2, FieldTaggedSerializer.UnknownFieldCount(opened));

            // V1 のまま編集して再保存 → V2 で開き直すと未来のフィールドが生きている。
            opened.Kept = 6;
            byte[] resaved = serializer.Serialize(opened);
            SchemaV2 reopened = serializer.Deserialize<SchemaV2>(resaved);
            Assert.Equal(6, reopened.Kept);
            Assert.Equal("future data", reopened.Added);
            Assert.Equal(9, reopened.AddedNested.Depth);
            Assert.Equal("deep", reopened.AddedNested.Label);
        }

        //--- 決定性(原則 7): 同一値 → 同一バイト列。 ---

        [Fact]
        public void Serialize_IsDeterministic()
        {
            var serializer = new FieldTaggedSerializer();
            AllKinds Make() => new()
            {
                Signed = 10,
                Text = "same",
                Numbers = new List<int> { 4, 5 },
                Reference = new AssetId(1, 2),
            };
            Assert.Equal(serializer.Serialize(Make()), serializer.Serialize(Make()));
        }

        [Fact]
        public void OmitDefaults_ProducesMinimalPayload()
        {
            var serializer = new FieldTaggedSerializer();
            byte[] bytes = serializer.Serialize(new AllKinds()); // 全フィールド既定
            Assert.Equal(6, bytes.Length); // magic(4) + version(2) のみ = フィールドゼロ
        }

        //--- スキーマ検証: [ZnProperty] オプトイン(未注釈は載らない)。 ---

        private sealed class OptIn
        {
            [ZnProperty] public int Saved { get; set; }
            public int NotSaved { get; set; } // 注釈なし = wire に載らない
        }

        [Fact]
        public void PropertiesWithoutZnProperty_AreNotSerialized()
        {
            var serializer = new FieldTaggedSerializer();
            byte[] bytes = serializer.Serialize(new OptIn { Saved = 7, NotSaved = 9 });

            OptIn restored = serializer.Deserialize<OptIn>(bytes);
            Assert.Equal(7, restored.Saved);
            Assert.Equal(0, restored.NotSaved);
        }
    }
}
