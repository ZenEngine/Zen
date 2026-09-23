using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// スクリプト型 schema の継承(ScriptData.md §1)をエディタ側で読めることを検証する。ランタイムは各 record に
    /// **宣言したフィールドだけ**を載せ、実際の基底を "super"、抽象の中間基底を constructible:false の record、継承
    /// フィールドの既定値を派生の "inheritedDefaults" として出す(ScriptingTests/ScriptSchemaHierarchyTest がその出力を検証)。
    /// エディタは super をたどってフィールドを合成し、既定値は最派生を優先し、作れない基底は追加候補に出さない。
    /// </summary>
    public sealed class ScriptSchemaInheritanceTests
    {
        private const string Json = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"Game.EnemyBase", "id":2, "category":"record", "super":"EntityComponent", "constructible":false,
            "fields":[ { "name":"BaseValue", "kind":"Float" }, { "name":"BaseName", "kind":"String" } ] },
          { "name":"Game.Grunt", "id":3, "category":"record", "super":"Game.EnemyBase", "constructible":true,
            "addComponentMenu":"Scripts/Grunt",
            "fields":[ { "name":"DerivedValue", "kind":"Int32", "default":2 } ],
            "inheritedDefaults":[ { "name":"BaseValue", "kind":"Float", "default":5.0 } ] }
        ] }
        """;

        [Fact]
        public void Fields_AreComposedAlongSuperWithoutDuplicates()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(Json);
            ZnClass grunt = reg.FindClass("Game.Grunt")!;
            var names = reg.GetAllFields(grunt).Select(static p => p.Name).OrderBy(static n => n, StringComparer.Ordinal).ToArray();
            Assert.Equal(new[] { "BaseName", "BaseValue", "DerivedValue" }, names);
        }

        [Fact]
        public void Defaults_UseMostDerivedInheritedDefault()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(Json);
            StructValue values = DefaultValues.ForClass(reg, reg.FindClass("Game.Grunt")!);
            Assert.Equal(5.0, Assert.IsType<ScalarValue>(values.Fields["BaseValue"]).AsDouble());
            Assert.Equal(2.0, Assert.IsType<ScalarValue>(values.Fields["DerivedValue"]).AsDouble());
        }

        [Fact]
        public void AbstractBase_IsNotAddableButDerivedIs()
        {
            var factory = new EntityFactory(ReflectionSchemaLoader.LoadFromJson(Json));
            IReadOnlyList<string> addable = factory.ComponentTypeNames();
            Assert.Contains("Game.Grunt", addable);
            Assert.DoesNotContain("Game.EnemyBase", addable);
            Assert.False(factory.Registry.FindClass("Game.EnemyBase")!.Constructible);
        }
    }
}
