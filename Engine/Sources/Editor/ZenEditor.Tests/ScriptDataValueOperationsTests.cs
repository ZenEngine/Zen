using System.Linq;
using System.Text.Json.Nodes;
using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;
using ZenEditor.ScriptData;

namespace ZenEditor.Tests
{
    /// <summary>
    /// assets.describe / get / set の中身(Docs/Design/GameVerificationLoop.md §8): スキーマからの項目・型・既定値・現在値、
    /// 検証(未知の項目・型不一致・SubclassOf の候補)、変更前後の値、エンコードの往復。
    /// </summary>
    public sealed class ScriptDataValueOperationsTests
    {
        private static readonly string Json = """
        { "schemaVersion":1, "types":[
          { "name":"ZenManaged.ScriptData", "id":1, "category":"record", "isClass":true, "constructible":false, "fields":[] },
          { "name":"Game.Rules", "id":2, "category":"record", "isClass":true, "constructible":true, "fields":[] },
          { "name":"Game.TurfRules", "id":3, "category":"record", "isClass":true, "super":"Game.Rules", "constructible":true, "fields":[] },
          { "name":"Game.WeaponDefinition", "id":4, "category":"record", "super":"ZenManaged.ScriptData", "constructible":true,
            "fields":[ { "name":"Acceleration", "kind":"Float", "default":12.0 },
                       { "name":"Ammo", "kind":"Int32", "default":100 },
                       { "name":"Automatic", "kind":"Bool", "default":false },
                       { "name":"Label", "kind":"String", "default":"shooter" },
                       { "name":"Rules", "kind":"TypeRef", "baseType":"Game.Rules" } ] }
        ] }
        """;

        private static TypeRegistry Registry() => ReflectionSchemaLoader.LoadFromJson(Json);

        private static ZnClass Weapon(TypeRegistry registry) => registry.FindClass("Game.WeaponDefinition")!;

        [Fact]
        public void Describe_ListsFieldsWithTypeDefaultAndValue()
        {
            TypeRegistry registry = Registry();
            ZnClass cls = Weapon(registry);
            var fields = ScriptDataValueOperations.Describe(registry, cls, []).ToDictionary(f => f.Name);

            Assert.Equal("float", fields["Acceleration"].Type);
            Assert.Equal(12.0, fields["Acceleration"].Default!.GetValue<double>());
            Assert.Equal(12.0, fields["Acceleration"].Value!.GetValue<double>()); // 値が空 = 既定値
            Assert.Equal("int", fields["Ammo"].Type);
            Assert.Equal("bool", fields["Automatic"].Type);
            Assert.Equal("string", fields["Label"].Type);
            Assert.Equal("subclassOf:Game.Rules", fields["Rules"].Type);
            Assert.Contains("Game.TurfRules", fields["Rules"].Choices!);
        }

        [Fact]
        public void Apply_ValidatesThenReportsBeforeAfterAndRoundTrips()
        {
            TypeRegistry registry = Registry();
            ZnClass cls = Weapon(registry);
            var request = (JsonObject)JsonNode.Parse("""{ "Acceleration": 14, "Ammo": 90, "Rules": "Game.TurfRules", "Label": "shooter" }""")!;

            ScriptDataValueOperations.ApplyResult result = ScriptDataValueOperations.Apply(registry, cls, [], request);

            Assert.True(result.Validated, string.Join("; ", result.Errors));
            Assert.NotNull(result.Encoded);
            var changes = result.Changes.ToDictionary(c => c.Name);
            Assert.Equal(3, changes.Count); // Label は同じ値なので変更に数えない
            Assert.Equal(12.0, changes["Acceleration"].Before!.GetValue<double>());
            Assert.Equal(14.0, changes["Acceleration"].After!.GetValue<double>());
            Assert.Equal("Game.TurfRules", changes["Rules"].After!.GetValue<string>());

            JsonNode? reread = ScriptDataValueOperations.Get(registry, cls, result.Encoded!, "Ammo", out bool found);
            Assert.True(found);
            Assert.Equal(90, reread!.GetValue<double>());
            JsonNode? all = ScriptDataValueOperations.Get(registry, cls, result.Encoded!, null, out _);
            Assert.Equal(14.0, all!["Acceleration"]!.GetValue<double>());
        }

        [Fact]
        public void Apply_RejectsUnknownFieldTypeMismatchAndBadSubclass_WithoutWriting()
        {
            TypeRegistry registry = Registry();
            ZnClass cls = Weapon(registry);
            var request = (JsonObject)JsonNode.Parse("""{ "Nope": 1, "Ammo": "many", "Rules": "Game.WeaponDefinition", "Automatic": true }""")!;

            ScriptDataValueOperations.ApplyResult result = ScriptDataValueOperations.Apply(registry, cls, [], request);

            Assert.False(result.Validated);
            Assert.Null(result.Encoded);
            Assert.Contains(result.Errors, e => e.StartsWith("Nope: unknown field"));
            Assert.Contains(result.Errors, e => e.StartsWith("Ammo: expected an integer"));
            Assert.Contains(result.Errors, e => e.StartsWith("Rules:") && e.Contains("Game.TurfRules"));
        }

        [Fact]
        public void Get_UnknownField_ReportsNotFound()
        {
            TypeRegistry registry = Registry();
            ScriptDataValueOperations.Get(registry, Weapon(registry), [], "Missing", out bool found);
            Assert.False(found);
        }
    }
}
