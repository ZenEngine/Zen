using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 型の旧名(schema "formerNames" = C# [FormerName] / C++ ZNCLASS(FormerName))でエディタの名前引きが
    /// 改名後の型へ解決されること(Docs/Design/ScriptData.md §3)。保存は正典名で書くので、開いて保存すれば置き換わる。
    /// </summary>
    public sealed class FormerNameSchemaTests
    {
        private const string Json = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"Game.Mover", "id":2, "category":"record", "super":"EntityComponent", "constructible":true,
            "formerNames":["Game.OldMover", "Legacy.Mover"], "fields":[ { "name":"Speed", "kind":"Float", "default":3.0 } ] },
          { "name":"Game.Rules", "id":3, "category":"record", "isClass":true, "constructible":true, "fields":[] },
          { "name":"Game.CoopRules", "id":4, "category":"record", "super":"Game.Rules", "constructible":true,
            "formerNames":["Game.TeamRules"], "fields":[] }
        ] }
        """;

        [Fact]
        public void FindClass_ResolvesFormerNamesToCanonicalType()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(Json);
            Assert.Equal("Game.Mover", reg.FindClass("Game.OldMover")!.Name);
            Assert.Equal("Game.Mover", reg.FindClass("Legacy.Mover")!.Name);
            Assert.True(reg.TryGetRenamed("Game.OldMover", out string canonical));
            Assert.Equal("Game.Mover", canonical);
            Assert.False(reg.TryGetRenamed("Game.Mover", out _)); // 正典名は旧名ではない
        }

        [Fact]
        public void CreateComponent_ByFormerName_UsesCanonicalType()
        {
            var factory = new EntityFactory(ReflectionSchemaLoader.LoadFromJson(Json));
            ComponentInstance component = factory.CreateComponent("Game.OldMover")!;
            Assert.Equal("Game.Mover", component.Type.Name); // 保存は正典名で書かれる
        }

        [Fact]
        public void TypeReference_WithFormerName_IsRenamedButNotAProblem()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(Json);
            Assert.Equal(TypeReferenceStatus.RenamedType, TypeReferences.Check(reg, "Game.Rules", "Game.TeamRules"));
            var values = new StructValue();
            values.Fields["Rules"] = new ScalarValue("Game.TeamRules");
            var fields = new[] { new Property { Name = "Rules", Type = ZnTypeRef.TypeReference("Game.Rules") } };
            Assert.Empty(TypeReferences.Validate(reg, fields, values)); // ランタイムも旧名で引けるので cook は通す
        }
    }
}
