using System.Linq;
using Xunit;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// EditCondition / InlineEditConditionToggle(C++ の ZNPROPERTY 属性 → schema.json → DetailPanel)。
    /// - スキーマの "editCondition" と flags "InlineEditConditionToggle" が Property へ入ること
    /// - 埋め込みトグルの bool は自分の行を持たず、値の行に ConditionToggle が付くこと
    /// - 条件の bool を切り替えると値の行の IsConditionMet が追従すること(編集子の有効/無効)
    /// - 埋め込みでない EditCondition は bool の行を残し、有効/無効だけ効くこと
    /// ポストプロセスの Params(override_* + 値)がこの形の最初の利用者。
    /// </summary>
    public class EditConditionTests
    {
        private sealed class NullEditors : IPropertyEditorRegistry
        {
            public Avalonia.Controls.Control? Create(PropertyHandle handle) => null;
        }

        // SchemaDump の出力と同じ形(BloomParams を struct フィールドに持つコンポーネント)。
        private const string SchemaJson = """
        {
          "schemaVersion": 1,
          "types": [
            {
              "name": "BloomParams", "category": "record",
              "fields": [
                { "name": "override_strength", "kind": "Bool", "flags": ["InlineEditConditionToggle"], "default": false },
                { "name": "override_radius", "kind": "Bool", "flags": ["InlineEditConditionToggle"], "default": false },
                { "name": "karisAverage", "kind": "Bool", "default": true },
                { "name": "strength", "kind": "Float", "editCondition": "override_strength", "default": 0.04 },
                { "name": "radius", "kind": "Float", "editCondition": "override_radius", "default": 0.85 },
                { "name": "maxMipCount", "kind": "UInt32", "default": 6 }
              ]
            },
            {
              "name": "EntityComponent", "category": "record", "fields": []
            },
            {
              "name": "BloomEffect", "category": "record", "super": "EntityComponent",
              "fields": [
                { "name": "_active", "kind": "Bool", "default": true },
                { "name": "_params", "kind": "Struct", "type": "BloomParams" },
                { "name": "_useLimit", "kind": "Bool", "default": false },
                { "name": "_limit", "kind": "Float", "editCondition": "_useLimit", "default": 1.0 }
              ]
            }
          ]
        }
        """;

        private static DetailRowContext Ctx(TypeRegistry reg) => new()
        {
            Registry = reg,
            Editors = new NullEditors(),
            RequestRebuild = _ => { },
        };

        [Fact]
        public void SchemaLoader_ReadsEditConditionAndInlineToggleFlag()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(SchemaJson);
            ZnStruct bloom = reg.FindStruct("BloomParams")!;
            Property overrideStrength = bloom.Fields.First(f => f.Name == "override_strength");
            Property strength = bloom.Fields.First(f => f.Name == "strength");
            Assert.True((overrideStrength.Flags & PropertyFlags.InlineEditConditionToggle) != 0);
            Assert.Null(overrideStrength.EditCondition);
            Assert.Equal("override_strength", strength.EditCondition);
            Assert.Null(bloom.Fields.First(f => f.Name == "maxMipCount").EditCondition);
        }

        [Fact]
        public void InlineToggle_HidesBoolRowAndEmbedsIntoValueRow()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(SchemaJson);
            ZnClass cls = reg.FindClass("BloomEffect")!;
            StructValue doc = DefaultValues.ForClass(reg, cls);
            var cats = DetailRowBuilder.Build(Ctx(reg), cls, new DocumentTarget(doc));

            DetailRow paramsRow = cats.SelectMany(c => c.Children).First(r => r.Handle?.Desc.Name == "_params");
            string[] childNames = paramsRow.Children.Select(r => r.Handle!.Desc.Name).ToArray();
            // override_* の行は出ない。値の行と品質の行だけ。
            Assert.Equal(new[] { "karisAverage", "strength", "radius", "maxMipCount" }, childNames);

            DetailRow strength = paramsRow.Children.First(r => r.Handle!.Desc.Name == "strength");
            Assert.NotNull(strength.ConditionToggle);
            Assert.False(strength.IsConditionMet); // override_strength = false → 編集不可

            DetailRow karis = paramsRow.Children.First(r => r.Handle!.Desc.Name == "karisAverage");
            Assert.Null(karis.ConditionToggle);
            Assert.True(karis.IsConditionMet);
        }

        [Fact]
        public void ConditionValueChange_UpdatesIsConditionMet()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(SchemaJson);
            ZnClass cls = reg.FindClass("BloomEffect")!;
            StructValue doc = DefaultValues.ForClass(reg, cls);
            var cats = DetailRowBuilder.Build(Ctx(reg), cls, new DocumentTarget(doc));
            DetailRow paramsRow = cats.SelectMany(c => c.Children).First(r => r.Handle?.Desc.Name == "_params");
            DetailRow strength = paramsRow.Children.First(r => r.Handle!.Desc.Name == "strength");

            // 条件の bool を、埋め込みトグルが書くのと同じハンドル(行が購読しているもの)経由で立てる。
            PropertyHandle condition = strength.ConditionHandle!;
            Assert.Equal("override_strength", condition.Desc.Name);
            condition.SetBool(true);
            Assert.True(strength.IsConditionMet);
            Assert.True(((ScalarValue)((StructValue)doc.Fields["_params"]).Fields["override_strength"]).AsBool());

            condition.SetBool(false);
            Assert.False(strength.IsConditionMet);
        }

        [Fact]
        public void PlainEditCondition_KeepsBoolRowAndOnlyGates()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(SchemaJson);
            ZnClass cls = reg.FindClass("BloomEffect")!;
            StructValue doc = DefaultValues.ForClass(reg, cls);
            var cats = DetailRowBuilder.Build(Ctx(reg), cls, new DocumentTarget(doc));
            var top = cats.SelectMany(c => c.Children).ToList();

            DetailRow useLimit = top.First(r => r.Handle?.Desc.Name == "_useLimit"); // 行は残る(InlineEditConditionToggle なし)
            DetailRow limit = top.First(r => r.Handle?.Desc.Name == "_limit");
            Assert.Null(limit.ConditionToggle);
            Assert.False(limit.IsConditionMet);
            useLimit.Handle!.SetBool(true);
            Assert.True(limit.IsConditionMet);
        }
    }
}
