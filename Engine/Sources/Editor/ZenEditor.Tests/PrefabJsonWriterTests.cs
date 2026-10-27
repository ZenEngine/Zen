using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Prefab.Cook;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Tests
{
    /// <summary>
    /// cook の中間 JSON(PrefabJsonWriter)。C# スクリプトコンポーネント(名前空間付き型名)は
    /// 「アンカー型名 + スクリプト型名 + ZTFS v2 blob(hex)」として出る(以前は skip)。
    /// blob は SceneSync の AttachComponent と同じエンコーダ(StructValueTaggedCodec)で作る=同じ真実。
    /// </summary>
    public sealed class PrefabJsonWriterTests
    {
        private static readonly AssetTypeId FakeClipTypeId = new AssetTypeId(0x504C4341); // 参照型 ID(値はテスト内で閉じる)

        private static TypeRegistry BuildSchema()
        {
            var component = new ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = Array.Empty<Property>() };
            var transform = new ZnClass
            {
                Id = "TransformComponent",
                Name = "TransformComponent",
                BaseId = "EntityComponent",
                Fields = new[] { new Property { Name = "_visibleFlag", Type = ZnTypeRef.Bool } },
            };
            // scripts.schema.json のオーバーレイ相当: 名前空間付きの型名。
            var script = new ZnClass
            {
                Id = "Game.Probe",
                Name = "Game.Probe",
                BaseId = "EntityComponent",
                Fields = new[]
                {
                    new Property { Name = "Speed", Type = ZnTypeRef.Float },
                    new Property { Name = "Clip", Type = ZnTypeRef.ResourceRef(FakeClipTypeId) },
                },
            };
            return new TypeRegistry("test", new ZnType[] { component, transform, script });
        }

        /// <summary>#87: long に入らない UInt64 もビットパターンのまま運ぶ(値は ZTFS v2。C++ の uint64_t へそのまま入る)。</summary>
        [Fact]
        public void UInt64AboveLongMax_IsWrittenAsUnsigned()
        {
            var component = new ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = Array.Empty<Property>() };
            var collider = new ZnClass
            {
                Id = "ColliderComponent",
                Name = "ColliderComponent",
                BaseId = "EntityComponent",
                Fields = new[]
                {
                    new Property { Name = "_collisionResponses", Type = ZnTypeRef.Integer(IntegerType.UInt64) },
                    new Property { Name = "_small", Type = ZnTypeRef.Integer(IntegerType.UInt64) },
                },
            };
            var registry = new TypeRegistry("test", new ZnType[] { component, collider });
            var factory = new EntityFactory(registry);
            var entity = new Entity("ground") { Id = new EntityId(1) };
            ComponentInstance instance = factory.CreateComponent("ColliderComponent")!;
            const ulong allBlock = 0xAAAA_AAAA_AAAA_AAAAul;
            instance.Values.Fields["_collisionResponses"] = new ScalarValue(unchecked((long)allBlock)); // エディタ内の表現
            instance.Values.Fields["_small"] = new ScalarValue(7L);
            entity.AddComponent(instance);

            string json = PrefabJsonWriter.Write(new[] { entity }, Array.Empty<AssetId>(), registry);
            using JsonDocument document = JsonDocument.Parse(json);
            byte[] blob = Convert.FromHexString(document.RootElement.GetProperty("entities")[0].GetProperty("components")[0]
                .GetProperty("fields").GetString()!);
            var roundTrip = new StructValue();
            StructValueTaggedCodec.Decode(blob, instance.Type, roundTrip, registry);
            Assert.Equal(allBlock, unchecked((ulong)Convert.ToInt64(Assert.IsType<ScalarValue>(roundTrip.Field("_collisionResponses")).Boxed)));
            Assert.Equal(7L, Convert.ToInt64(Assert.IsType<ScalarValue>(roundTrip.Field("_small")).Boxed));
        }

        [Fact]
        public void ScriptComponent_IsWrittenAsAnchorWithZtfsBlob()
        {
            TypeRegistry registry = BuildSchema();
            var factory = new EntityFactory(registry);
            var entity = new Entity("scripted") { Id = new EntityId(1) };
            ComponentInstance transform = factory.CreateComponent("TransformComponent")!;
            entity.AddComponent(transform);
            ComponentInstance script = factory.CreateComponent("Game.Probe")!;
            AssetId clip = AssetId.New();
            script.Values.Fields["Speed"] = new ScalarValue(2.5f);
            script.Values.Fields["Clip"] = new ScalarValue(clip.ToString());
            entity.AddComponent(script);

            var dependencies = PrefabJsonWriter.CollectAssetReferences(new[] { entity }, registry);
            Assert.Contains(clip, dependencies); // スクリプトの参照も Imports に入る

            string json = PrefabJsonWriter.Write(new[] { entity }, dependencies, registry);
            using JsonDocument document = JsonDocument.Parse(json);
            JsonElement components = document.RootElement.GetProperty("entities")[0].GetProperty("components");
            Assert.Equal(2, components.GetArrayLength());

            JsonElement scriptNode = components[1];
            Assert.Equal(PrefabJsonWriter.ScriptComponentTypeName, scriptNode.GetProperty("type").GetString());
            Assert.Equal("Game.Probe", scriptNode.GetProperty("script").GetString());
            Assert.False(scriptNode.TryGetProperty("properties", out _)); // 値は blob 側だけ(二重の真実を作らない)

            byte[] blob = Convert.FromHexString(scriptNode.GetProperty("fields").GetString()!);
            byte[] expected = StructValueTaggedCodec.Encode(script.Type, script.Values, registry);
            Assert.Equal(expected, blob);

            // blob は同じ codec で往復できる(managed 側が読む形)。
            var roundTrip = new StructValue();
            StructValueTaggedCodec.Decode(blob, script.Type, roundTrip, registry);
            Assert.Equal(2.5f, Convert.ToSingle(Assert.IsType<ScalarValue>(roundTrip.Field("Speed")).Boxed));
            Assert.Equal(clip.ToString(), Assert.IsType<ScalarValue>(roundTrip.Field("Clip")).AsString());
        }

        /// <summary>
        /// 参照の使われ方(VideoMemoryBudget.md §8.2 段階 4): ZNPROPERTY(FullMipResidency) のフィールドから来た参照は
        /// FullMipResidency、それ以外は None。同じ参照が両方から来れば OR。ImportMap 行(byte 21)へ書かれて往復する。
        /// </summary>
        [Fact]
        public void ReferenceUsage_FollowsFieldFlagAndRoundTripsThroughImportMap()
        {
            var component = new ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = Array.Empty<Property>() };
            var foliage = new ZnClass
            {
                Id = "Game.Scatter",
                Name = "Game.Scatter",
                BaseId = "EntityComponent",
                Fields = new[]
                {
                    new Property { Name = "Density", Type = ZnTypeRef.ResourceRef(FakeClipTypeId), Flags = PropertyFlags.FullMipResidency },
                    new Property { Name = "Albedo", Type = ZnTypeRef.ResourceRef(FakeClipTypeId) },
                    new Property { Name = "Other", Type = ZnTypeRef.ResourceRef(FakeClipTypeId) },
                },
            };
            var registry = new TypeRegistry("test", new ZnType[] { component, foliage });
            var factory = new EntityFactory(registry);
            var entity = new Entity("scatter") { Id = new EntityId(1) };
            ComponentInstance scatter = factory.CreateComponent("Game.Scatter")!;
            AssetId density = AssetId.New();
            AssetId albedo = AssetId.New();
            scatter.Values.Fields["Density"] = new ScalarValue(density.ToString());
            scatter.Values.Fields["Albedo"] = new ScalarValue(albedo.ToString());
            scatter.Values.Fields["Other"] = new ScalarValue(density.ToString()); // 同じ参照を宣言なしのフィールドからも
            entity.AddComponent(scatter);

            IReadOnlyDictionary<AssetId, AssetRefUsage> usages = PrefabJsonWriter.CollectAssetReferenceUsages(new[] { entity }, registry);
            Assert.Equal(AssetRefUsage.FullMipResidency, usages[density]);
            Assert.Equal(AssetRefUsage.None, usages[albedo]);
            Assert.Equal(new[] { density, albedo }, PrefabJsonWriter.CollectAssetReferences(new[] { entity }, registry));

            string path = Path.Combine(Path.GetTempPath(), $"ZenImportUsage_{Guid.NewGuid():N}.znasset");
            try
            {
                var header = new AssetFileHeader { AssetId = AssetId.New(), AssetTypeId = FakeClipTypeId, IsProduct = true };
                header.Imports.Add(new AssetImport(density, AssetRefKind.Hard) { Usage = usages[density] });
                header.Imports.Add(new AssetImport(albedo, AssetRefKind.Hard));
                using (FileStream stream = File.Create(path))
                {
                    AssetFile.Write(stream, header, new byte[4]);
                }
                Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader read));
                Assert.Equal(AssetRefUsage.FullMipResidency, read.Imports[0].Usage);
                Assert.Equal(AssetRefUsage.None, read.Imports[1].Usage);
            }
            finally
            {
                File.Delete(path);
            }
        }
    }
}
