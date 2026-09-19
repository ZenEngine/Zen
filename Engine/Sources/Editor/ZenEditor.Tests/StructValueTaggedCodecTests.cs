using System.Collections.Generic;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <see cref="StructValueTaggedCodec"/>(スキーマ駆動 StructValue ⇄ ZTFS v2)の検証。
    /// C++ ランタイムが `ParseFieldTagged` + reflection で読む wire なので、ZTFS ヘッダ(magic/v2)と
    /// フィールド名キーの往復、ResourceRef の AssetRef 表現、nested struct を確認する。
    /// </summary>
    public sealed class StructValueTaggedCodecTests
    {
        // C++ TransformComponent/StaticMeshComponent 相当のミニスキーマ。
        private static TypeRegistry BuildSchema()
        {
            var vector3 = new ZnStruct
            {
                Id = "Vector3f",
                Name = "Vector3f",
                Fields = new[]
                {
                    new Property { Name = "_x", Type = ZnTypeRef.Float },
                    new Property { Name = "_y", Type = ZnTypeRef.Float },
                    new Property { Name = "_z", Type = ZnTypeRef.Float },
                },
            };
            var component = new ZnClass
            {
                Id = "StaticMeshComponent",
                Name = "StaticMeshComponent",
                Fields = new[]
                {
                    new Property { Name = "_translation", Type = ZnTypeRef.Struct("Vector3f") },
                    new Property { Name = "_intensity", Type = ZnTypeRef.Float },
                    // アセット参照であることは型(ResourceTypeId)が運ぶ(Meta ではない)。
                    new Property { Name = "_mesh", Type = ZnTypeRef.ResourceRef(new AssetTypeId(1213420621)) },
                    // 参照の配列(per-slot マテリアル相当)。要素の型記述が ResourceTypeId を持つ。
                    new Property
                    {
                        Name = "_overrideMaterials",
                        Type = ZnTypeRef.Array(ZnTypeRef.ResourceRef(new AssetTypeId(1296127052))),
                    },
                },
            };
            return new TypeRegistry("test", new ZnType[] { vector3, component });
        }

        [Fact]
        public void Encode_ProducesZtfsDocument_AndRoundTrips()
        {
            TypeRegistry schema = BuildSchema();
            ZnClass cls = schema.FindClass("StaticMeshComponent")!;

            var meshId = new AssetId(0x952A4FA3B75C1635UL, 0x9B6B69A65BDE4594UL);
            var translation = new StructValue();
            translation.Fields["_x"] = new ScalarValue(1.5);
            translation.Fields["_y"] = new ScalarValue(-2.0);
            translation.Fields["_z"] = new ScalarValue(3.25);
            var values = new StructValue();
            values.Fields["_translation"] = translation;
            values.Fields["_intensity"] = new ScalarValue(0.75);
            values.Fields["_mesh"] = new ScalarValue(meshId.ToString());

            byte[] payload = StructValueTaggedCodec.Encode(cls, values, schema);

            // C++ ParseFieldTagged が読む完全な ZTFS document('ZTFS' magic + version 2)。
            Assert.True(payload.Length > 6);
            Assert.Equal((byte)'Z', payload[0]);
            Assert.Equal((byte)'T', payload[1]);
            Assert.Equal((byte)'F', payload[2]);
            Assert.Equal((byte)'S', payload[3]);
            Assert.Equal(2, payload[4] | (payload[5] << 8));

            var restored = new StructValue();
            StructValueTaggedCodec.Decode(payload, cls, restored, schema);

            var t = Assert.IsType<StructValue>(restored.Field("_translation"));
            Assert.Equal(1.5, ((ScalarValue)t.Field("_x")!).AsDouble(), 5);
            Assert.Equal(-2.0, ((ScalarValue)t.Field("_y")!).AsDouble(), 5);
            Assert.Equal(3.25, ((ScalarValue)t.Field("_z")!).AsDouble(), 5);
            Assert.Equal(0.75, ((ScalarValue)restored.Field("_intensity")!).AsDouble(), 5);
            // ResourceRef は wire 上 AssetRef(16B)だが、エディタ表現(guid 文字列)へ戻る。
            Assert.Equal(meshId.ToString(), ((ScalarValue)restored.Field("_mesh")!).AsString());
        }

        [Fact]
        public void Encode_OmitsInvalidResourceRef()
        {
            TypeRegistry schema = BuildSchema();
            ZnClass cls = schema.FindClass("StaticMeshComponent")!;
            var values = new StructValue();
            values.Fields["_mesh"] = new ScalarValue(string.Empty); // 参照なし

            byte[] payload = StructValueTaggedCodec.Encode(cls, values, schema);
            var restored = new StructValue();
            StructValueTaggedCodec.Decode(payload, cls, restored, schema);
            Assert.Null(restored.Field("_mesh")); // フィールドごと省略(既定のまま)
        }

        [Fact]
        public void ArrayOfResourceRef_RoundTrips_AndKeepsSlotPositions()
        {
            TypeRegistry schema = BuildSchema();
            ZnClass cls = schema.FindClass("StaticMeshComponent")!;

            var mat0 = new AssetId(0x1111111111111111UL, 0x2222222222222222UL);
            var mat2 = new AssetId(0x3333333333333333UL, 0x4444444444444444UL);
            var array = new ArrayValue();
            array.Items.Add(new ScalarValue(mat0.ToString()));
            array.Items.Add(new ScalarValue(string.Empty)); // slot1 = 参照なし(位置は保たれる)
            array.Items.Add(new ScalarValue(mat2.ToString()));
            var values = new StructValue();
            values.Fields["_overrideMaterials"] = array;

            byte[] payload = StructValueTaggedCodec.Encode(cls, values, schema);
            var restored = new StructValue();
            StructValueTaggedCodec.Decode(payload, cls, restored, schema);

            var back = Assert.IsType<ArrayValue>(restored.Field("_overrideMaterials"));
            Assert.Equal(3, back.Items.Count); // 無効 slot も Null で位置維持(index=materialSlot 意味論)
            Assert.Equal(mat0.ToString(), ((ScalarValue)back.Items[0]).AsString());
            Assert.Equal(string.Empty, ((ScalarValue)back.Items[1]).AsString());
            Assert.Equal(mat2.ToString(), ((ScalarValue)back.Items[2]).AsString());
        }
    }
}
