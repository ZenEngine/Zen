using System;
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
    }
}
