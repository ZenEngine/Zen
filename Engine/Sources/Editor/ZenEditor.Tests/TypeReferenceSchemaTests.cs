using Xunit;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 型参照(C# SubclassOf&lt;T&gt;。schema の kind "TypeRef" + baseType)をエディタ側で読めること、候補の列挙と
    /// 値の検査が schema の継承(super / isClass の根)に従うことを検証する(Docs/Design/ScriptData.md §2)。
    /// ランタイムの出力の形は ScriptingTests/ScriptSubclassOfTest が検証する。
    /// </summary>
    public sealed class TypeReferenceSchemaTests
    {
        private const string Json = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"Game.Rules", "id":2, "category":"record", "isClass":true, "constructible":true, "fields":[] },
          { "name":"Game.TeamRulesBase", "id":3, "category":"record", "super":"Game.Rules", "constructible":false, "fields":[] },
          { "name":"Game.CoopRules", "id":4, "category":"record", "super":"Game.TeamRulesBase", "constructible":true, "fields":[] },
          { "name":"Game.Other", "id":5, "category":"record", "isClass":true, "constructible":true, "fields":[] },
          { "name":"Game.Settings", "id":6, "category":"record", "super":"EntityComponent", "constructible":true, "fields":[
              { "name":"Rules", "kind":"TypeRef", "baseType":"Game.Rules" },
              { "name":"More", "kind":"Vector", "element":{ "kind":"TypeRef", "baseType":"Game.Rules" } } ] }
        ] }
        """;

        [Fact]
        public void Loader_MapsTypeRefAndReadsRootWithoutSuperAsClass()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(Json);
            Assert.NotNull(reg.FindClass("Game.Rules"));   // isClass: 派生が別ファイルでも class
            Assert.NotNull(reg.FindClass("Game.Other"));   // 派生が 1 つも無い根でも class
            ZnClass settings = reg.FindClass("Game.Settings")!;
            ZnTypeRef rules = settings.Fields.Single(static f => f.Name == "Rules").Type;
            Assert.True(rules.IsTypeReference);
            Assert.Equal("Game.Rules", rules.SubclassBaseName);
            Assert.Equal(TypeKind.String, rules.Kind); // 値は型名の文字列
            ZnTypeRef more = settings.Fields.Single(static f => f.Name == "More").Type;
            Assert.True(more.Element!.IsTypeReference);
        }

        [Fact]
        public void Candidates_AreConstructibleDerivedClassesIncludingBase()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(Json);
            string[] names = TypeReferences.Candidates(reg, "Game.Rules").Select(static c => c.Name).ToArray();
            Assert.Equal(new[] { "Game.CoopRules", "Game.Rules" }, names); // 抽象の中間と無関係の型は出ない
        }

        [Fact]
        public void Check_ClassifiesValues()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(Json);
            Assert.Equal(TypeReferenceStatus.None, TypeReferences.Check(reg, "Game.Rules", ""));
            Assert.Equal(TypeReferenceStatus.Valid, TypeReferences.Check(reg, "Game.Rules", "Game.CoopRules"));
            Assert.Equal(TypeReferenceStatus.UnknownType, TypeReferences.Check(reg, "Game.Rules", "Game.Renamed"));
            Assert.Equal(TypeReferenceStatus.NotDerived, TypeReferences.Check(reg, "Game.Rules", "Game.Other"));
            Assert.Equal(TypeReferenceStatus.NotConstructible, TypeReferences.Check(reg, "Game.Rules", "Game.TeamRulesBase"));
        }

        [Fact]
        public void Validate_ReportsOnlyProblemsIncludingArrayElements()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(Json);
            ZnClass settings = reg.FindClass("Game.Settings")!;
            var values = new StructValue();
            values.Fields["Rules"] = new ScalarValue("Game.CoopRules");
            var more = new ArrayValue();
            more.Items.Add(new ScalarValue("Game.Rules"));
            more.Items.Add(new ScalarValue("Game.Other"));
            values.Fields["More"] = more;

            var problems = TypeReferences.Validate(reg, reg.GetAllFields(settings), values);
            var problem = Assert.Single(problems);
            Assert.Equal("More[1]", problem.Path);
            Assert.Equal(TypeReferenceStatus.NotDerived, problem.Status);
        }
    }
}
