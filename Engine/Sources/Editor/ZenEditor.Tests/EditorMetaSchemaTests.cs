using System.Linq;
using Xunit;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// エディタ向けの属性(C++ の ZNPROPERTY(ColorGradingMode = Gain) → schema.json の "meta" → Property.Meta)。
    /// 詳細パネルはこれでカラーホイールを出す(Docs/Design/ColorGrading.md §6)。属性の無い項目の Meta は空のまま。
    /// </summary>
    public class EditorMetaSchemaTests
    {
        // SchemaDump の出力と同じ形(ColorGradingParams の一部)。
        private const string SchemaJson = """
        {
          "schemaVersion": 1,
          "types": [
            {
              "name": "Vector4f", "category": "record",
              "fields": [
                { "name": "_x", "kind": "Float" }, { "name": "_y", "kind": "Float" },
                { "name": "_z", "kind": "Float" }, { "name": "_w", "kind": "Float" }
              ]
            },
            {
              "name": "ColorGradingParams", "category": "record",
              "fields": [
                { "name": "override_gain", "kind": "Bool", "flags": ["InlineEditConditionToggle"], "default": false },
                { "name": "gain", "kind": "Struct", "type": "Vector4f", "editCondition": "override_gain", "meta": { "ColorGradingMode": "Gain" } },
                { "name": "contrast", "kind": "Float", "default": 1.0 }
              ]
            }
          ]
        }
        """;

        [Fact]
        public void SchemaLoader_ReadsEditorMetaAlongsideEditCondition()
        {
            TypeRegistry reg = ReflectionSchemaLoader.LoadFromJson(SchemaJson);
            ZnStruct grading = reg.FindStruct("ColorGradingParams")!;
            Property gain = grading.Fields.First(f => f.Name == "gain");
            Assert.Equal("Gain", gain.GetMeta(PropertyEditorRegistry.ColorGradingModeMeta));
            Assert.Equal("override_gain", gain.EditCondition); // 同じ Meta に入る既存の属性も残る
            Assert.Null(grading.Fields.First(f => f.Name == "contrast").GetMeta(PropertyEditorRegistry.ColorGradingModeMeta));
        }
    }
}
