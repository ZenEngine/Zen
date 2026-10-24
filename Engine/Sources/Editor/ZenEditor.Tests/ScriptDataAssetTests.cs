using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;
using ZenEditor.ScriptData;
using ZenEditor.ScriptData.Cook;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ScriptData 資産のドメイン層(Docs/Design/ScriptData.md §4): 作成・値の保存と参照の写し・cook の検査と依存。
    /// クラスの形はスクリプト型 schema(ここでは手書き JSON。ランタイムの出力は ScriptingTests/ScriptDataTest が検証)。
    /// </summary>
    public sealed class ScriptDataAssetTests
    {
        private const uint PrefabTypeId = 0x211FBB06u; // "Zen.Prefab"

        private static readonly string Json = """
        { "schemaVersion":1, "types":[
          { "name":"ZenManaged.ScriptData", "id":1, "category":"record", "isClass":true, "constructible":false, "fields":[] },
          { "name":"Game.Rules", "id":2, "category":"record", "isClass":true, "constructible":true, "fields":[] },
          { "name":"Game.Unrelated", "id":3, "category":"record", "isClass":true, "constructible":true, "fields":[] },
          { "name":"Game.EnemyDefinition", "id":4, "category":"record", "super":"ZenManaged.ScriptData", "constructible":true,
            "createMenu":"Game/Enemy", "formerNames":["Game.OldEnemyDefinition"],
            "fields":[ { "name":"Health", "kind":"Int32", "default":10 },
                       { "name":"Body", "kind":"ResourceRef", "resourceTypeId":PREFAB },
                       { "name":"Rules", "kind":"TypeRef", "baseType":"Game.Rules" } ] },
          { "name":"Game.AbstractDefinition", "id":5, "category":"record", "super":"ZenManaged.ScriptData", "constructible":false, "fields":[] },
          { "name":"Game.PlainDefinition", "id":6, "category":"record", "super":"ZenManaged.ScriptData", "constructible":true, "fields":[] }
        ] }
        """.Replace("PREFAB", PrefabTypeId.ToString());

        private static TypeRegistry Registry() => ReflectionSchemaLoader.LoadFromJson(Json);

        private static AssetSerializer MakeSerializer(TypeRegistry? reflection, out AssetTypeRegistry types)
        {
            types = new AssetTypeRegistry();
            ScriptDataContribution.Register(types, reflection);
            return new AssetSerializer(types);
        }

        /// <summary>EnemyDefinition の値(Health / Body / Rules)を ZTFS へ。</summary>
        private static byte[] EnemyValues(TypeRegistry registry, AssetId body, string rules)
        {
            ZnClass cls = registry.FindClass("Game.EnemyDefinition")!;
            StructValue values = DefaultValues.ForClass(registry, cls);
            values.Fields["Health"] = new ScalarValue(42L);
            values.Fields["Body"] = new ScalarValue(body.ToString());
            values.Fields["Rules"] = new ScalarValue(rules);
            return ScriptDataTypes.Encode(registry, cls, values);
        }

        [Fact]
        public void Candidates_AreConstructibleScriptDataClassesWithMenuFirst()
        {
            string[] names = ScriptDataTypes.Candidates(Registry()).Select(static c => c.Name).ToArray();
            Assert.Equal(new[] { "Game.EnemyDefinition", "Game.PlainDefinition" }, names); // 抽象・根・無関係は出ない
        }

        [Fact]
        public void Factory_WithoutPicker_RequiresTypeName()
        {
            var factory = new ScriptDataFactory();
            var empty = (ScriptDataCreateOptions)factory.CreateDefaultOptions()!;
            Assert.False(factory.ConfigureAsync(empty, "/Content").GetAwaiter().GetResult()); // 型の無い ScriptData は作らない
            var options = new ScriptDataCreateOptions { TypeName = "Game.EnemyDefinition" };
            Assert.True(factory.ConfigureAsync(options, "/Content").GetAwaiter().GetResult());
            var asset = Assert.IsType<ScriptDataAsset>(factory.Create(options));
            Assert.Equal("Game.EnemyDefinition", asset.TypeName);
            Assert.Empty(asset.Values); // 空 = クラスの既定値
        }

        [Fact]
        public void Values_RoundTripThroughDocumentAndTrackReferences()
        {
            TypeRegistry registry = Registry();
            AssetId body = AssetId.New();
            var asset = new ScriptDataAsset { TypeName = "Game.EnemyDefinition" };
            asset.SetValues(EnemyValues(registry, body, "Game.Rules"));
            Assert.Equal(new[] { body }, asset.References);

            StructValue back = ScriptDataTypes.Decode(registry, registry.FindClass("Game.EnemyDefinition")!, asset.Values);
            Assert.Equal(42L, Assert.IsType<ScalarValue>(back.Fields["Health"]).AsInt());
            Assert.Equal("Game.Rules", Assert.IsType<ScalarValue>(back.Fields["Rules"]).AsString());
        }

        [Fact]
        public void Serialize_RoundTrips_AndSourceImportsCarryValueReferences()
        {
            TypeRegistry registry = Registry();
            AssetSerializer serializer = MakeSerializer(registry, out _);
            AssetId body = AssetId.New();
            var asset = new ScriptDataAsset { TypeName = "Game.EnemyDefinition" };
            asset.SetValues(EnemyValues(registry, body, "Game.Rules"));
            string path = Path.Combine(Path.GetTempPath(), "ZenScriptData_" + Guid.NewGuid().ToString("N") + ".znasset");
            try
            {
                File.WriteAllBytes(path, serializer.Write(asset, AssetId.New(), editorMetadata: null));
                var back = Assert.IsType<ScriptDataAsset>(serializer.Read(path));
                Assert.Equal(asset.TypeName, back.TypeName);
                Assert.Equal(asset.Values, back.Values);
                Assert.Equal(new[] { body }, back.References);
                Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader header));
                Assert.Contains(header.Imports, import => import.Id == body); // 値の中の参照がソースの依存にも載る
            }
            finally
            {
                if (File.Exists(path)) { File.Delete(path); }
            }
        }

        [Fact]
        public void Cook_WritesProductWithHardDependenciesFromValues()
        {
            TypeRegistry registry = Registry();
            AssetSerializer serializer = MakeSerializer(registry, out AssetTypeRegistry types);
            AssetId id = AssetId.New();
            AssetId body = AssetId.New();
            var asset = new ScriptDataAsset { TypeName = "Game.EnemyDefinition" };
            asset.SetValues(EnemyValues(registry, body, "Game.Rules"));
            string src = Path.Combine(Path.GetTempPath(), "ZenScriptDataSrc_" + Guid.NewGuid().ToString("N") + ".znasset");
            string dst = Path.Combine(Path.GetTempPath(), "ZenScriptDataCooked_" + Guid.NewGuid().ToString("N") + ".znasset");
            try
            {
                File.WriteAllBytes(src, serializer.Write(asset, id, editorMetadata: null));
                Assert.True(types.TryGetType(typeof(ScriptDataAsset), out AssetTypeDescriptor descriptor));
                var cooker = Assert.IsAssignableFrom<IInProcessAssetCooker>(descriptor.Cooker);
                AssetCookResult result = cooker.Cook(new AssetCookContext { AssetFilePath = src, OutputPath = dst });
                Assert.True(result.Success, string.Join("\n", result.Errors));
                Assert.Contains(body, result.Dependencies);

                Assert.True(AssetFile.TryReadHeader(dst, out AssetFileHeader header));
                Assert.True(header.IsProduct);
                Assert.Equal(id, header.AssetId);
                Assert.Equal(AssetTypeId.Hash("Zen.ScriptData"), header.AssetTypeId);
                Assert.Equal(ZenEditor.Generated.Cpp.ScriptDataProductWriter.ProductVersion, header.SchemaVersion);
                AssetImport import = Assert.Single(header.Imports);
                Assert.Equal(body, import.Id);
                Assert.Equal(AssetRefKind.Hard, import.Kind);
            }
            finally
            {
                if (File.Exists(src)) { File.Delete(src); }
                if (File.Exists(dst)) { File.Delete(dst); }
            }
        }

        [Theory]
        [InlineData("", "型が指定されていません")]
        [InlineData("Game.Missing", "見つかりません")]
        [InlineData("Game.Unrelated", "ScriptData の派生ではありません")]
        [InlineData("Game.AbstractDefinition", "作れない型")]
        public void Build_RejectsInvalidTypes(string typeName, string message)
        {
            var errors = new List<string>();
            var warnings = new List<string>();
            Assert.Null(ScriptDataCooker.Build(new ScriptDataAsset { TypeName = typeName }, Registry(), errors, warnings));
            Assert.Contains(errors, e => e.Contains(message, StringComparison.Ordinal));
        }

        [Fact]
        public void Build_RejectsInvalidTypeReferenceInValues()
        {
            TypeRegistry registry = Registry();
            var asset = new ScriptDataAsset { TypeName = "Game.EnemyDefinition" };
            asset.SetValues(EnemyValues(registry, AssetId.New(), "Game.Unrelated")); // Rules の派生ではない
            var errors = new List<string>();
            Assert.Null(ScriptDataCooker.Build(asset, registry, errors, new List<string>()));
            Assert.Contains(errors, e => e.StartsWith("Rules = Game.Unrelated", StringComparison.Ordinal));
        }

        [Fact]
        public void Build_WritesCanonicalNameForFormerName()
        {
            var warnings = new List<string>();
            var writer = ScriptDataCooker.Build(new ScriptDataAsset { TypeName = "Game.OldEnemyDefinition" }, Registry(),
                new List<string>(), warnings);
            Assert.NotNull(writer);
            Assert.Equal("Game.EnemyDefinition", writer!.TypeName);
            Assert.Contains(warnings, w => w.Contains("改名", StringComparison.Ordinal));
        }

        [Fact]
        public void Build_WithoutSchema_PassesWithWarning()
        {
            var warnings = new List<string>();
            var writer = ScriptDataCooker.Build(new ScriptDataAsset { TypeName = "Game.Anything" }, reflection: null,
                new List<string>(), warnings);
            Assert.NotNull(writer);
            Assert.Single(warnings);
        }
    }
}
