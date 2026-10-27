using System.Collections.Generic;
using System.Linq;
using System.Text.Json.Nodes;
using ZenEditor.Reflection;

namespace ZenEditor.ScriptData
{
    /// <summary>
    /// ScriptData の値の読み書き(assets.describe / get / set。Docs/Design/AgentOperations.md §8・GameVerificationLoop.md §8)。
    /// スキーマの出どころはスクリプト型 schema(<see cref="TypeRegistry"/>)= エディタの詳細パネルと同じ。制約(ClampMin/ClampMax/Units)は
    /// <see cref="Property.Meta"/> から。値は JSON(<see cref="PropertyValueJson"/> と同じ表現)で受け渡す。項目の説明は <see cref="PropertyDescriptions"/>、
    /// 検証と変更の計算は <see cref="PropertyValuePatch"/>(コンポーネント・CLR のアセットと同じ 1 つ)。
    /// </summary>
    public static class ScriptDataValueOperations
    {
        /// <summary>1 つの葉の変更。<see cref="Name"/> は <see cref="PropertyValuePatch.FieldChange.Path"/> と同じ形("a.b"、配列の中は "a[2]")。</summary>
        public sealed record FieldChange(string Name, JsonNode? Before, JsonNode? After);

        public sealed record ApplyResult(IReadOnlyList<string> Errors, IReadOnlyList<FieldChange> Changes, byte[]? Encoded)
        {
            public bool Validated => Errors.Count == 0;
        }

        /// <summary>クラスを引く(旧名も)。無ければ理由付きで null。</summary>
        public static ZnClass? ResolveClass(TypeRegistry registry, string typeName, out string error)
        {
            ZnClass? cls = ScriptDataTypes.ResolveClass(registry, typeName);
            error = cls == null
                ? $"the ScriptData class '{typeName}' is not in the script schema (is the game assembly built and the schema exported?)"
                : string.Empty;
            return cls;
        }

        /// <summary>全項目の説明(<see cref="PropertyDescriptions"/>。値の無い項目は既定値)。</summary>
        public static IReadOnlyList<PropertyDescriptions.FieldInfo> Describe(TypeRegistry registry, ZnClass cls, byte[] values) =>
            PropertyDescriptions.Describe(registry, registry.GetAllFields(cls), ScriptDataTypes.Decode(registry, cls, values), DefaultValues.ForClass(registry, cls));

        /// <summary>1 項目(null = 全部を JSON オブジェクトで)。無い項目は null を返す(呼び出し側がエラーにする)。</summary>
        public static JsonNode? Get(TypeRegistry registry, ZnClass cls, byte[] values, string? fieldName, out bool found)
        {
            StructValue current = ScriptDataTypes.Decode(registry, cls, values);
            IReadOnlyList<Property> fields = registry.GetAllFields(cls);
            if (string.IsNullOrEmpty(fieldName))
            {
                found = true;
                return PropertyDescriptions.ToJson(fields, current, DefaultValues.ForClass(registry, cls));
            }
            Property? target = fields.FirstOrDefault(f => f.MatchesName(fieldName));
            found = target != null;
            return target == null ? null : PropertyDescriptions.ToNode(current.Field(target.Name));
        }

        /// <summary>
        /// 検証 → 変更の計算 → エンコード(<see cref="PropertyValuePatch"/>)。Errors が空でないときは何も書かない(Encoded = null)。
        /// 値の無い項目は <see cref="ScriptDataTypes.Decode"/> が既定値で起こす(Describe と同じ見え方 = 同じ値なら変更に数えない)。
        /// </summary>
        public static ApplyResult Apply(TypeRegistry registry, ZnClass cls, byte[] values, JsonObject requested, PropertyValuePatch.IReferenceForms? references = null)
        {
            IReadOnlyList<Property> fields = registry.GetAllFields(cls);
            StructValue current = ScriptDataTypes.Decode(registry, cls, values);
            PropertyValuePatch.Result result = PropertyValuePatch.Apply(registry, fields, current, requested, references);
            byte[]? encoded = result.Validated ? ScriptDataTypes.Encode(registry, cls, current) : null;
            return new ApplyResult(result.Errors, result.Changes.Select(c => new FieldChange(c.Path, c.Before, c.After)).ToList(), encoded);
        }
    }
}
