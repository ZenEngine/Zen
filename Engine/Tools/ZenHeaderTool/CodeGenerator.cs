using System.Text;

namespace Zen.Tools.ZenHeaderTool;

internal static class CodeGenerator
{
    /** モジュール1つ分の <Module>.generated.cpp を生成する。 */
    public static string Generate(string moduleDir, List<ReflectedType> types,
        Dictionary<string, ProductTypeLayout>? productLayouts = null)
    {
        // 決定論的な出力(ヘッダパス→型出現順)。
        var ordered = types
            .OrderBy(t => t.HeaderPath, StringComparer.OrdinalIgnoreCase)
            .ToList();

        var builder = new StringBuilder(16 * 1024);
        builder.AppendLine("// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。");
        builder.AppendLine("// 再生成: ZenHeaderTool <SourcesRoot>");
        builder.AppendLine("#include <ZnCore/Reflection/TypeInfo.h>");
        if (ordered.Any(t => t.IsProduct))
        {
            builder.AppendLine("#include <cstddef> // offsetof(product レイアウト検証)");
        }

        foreach (string include in ordered.Select(t => MakeInclude(moduleDir, t.HeaderPath)).Distinct())
        {
            builder.AppendLine(include);
        }

        // Vector3f を wire に使う product があるモジュールでは、公認の前提(レイアウト凍結)を
        // コンパイラで固定する。成分順(x@0/y@4/z@8)は C# writer が決め打ちしており、
        // ここが割れたら SIMD 化等の変更は wire 公認の約束違反 = 設計判断からやり直すこと。
        bool usesVector3f = productLayouts != null && productLayouts.Values.Any(
            l => l.Fields.Any(f => f.TypeText == "Vector3f" || f.SpanElementType == "Vector3f"));
        if (usesVector3f)
        {
            builder.AppendLine("#include <ZnCore/Math/Vector3.h>");
            builder.AppendLine("#include <type_traits>");
            builder.AppendLine();
            builder.AppendLine("static_assert(sizeof(::zen::Vector3f) == 12, \"Vector3f は wire 公認型: レイアウト変更不可\");");
            builder.AppendLine("static_assert(alignof(::zen::Vector3f) == 4, \"Vector3f は wire 公認型: レイアウト変更不可\");");
            builder.AppendLine("static_assert(std::is_trivially_copyable_v<::zen::Vector3f>, \"Vector3f は wire 公認型: トリビアル必須\");");
        }

        foreach (ReflectedType type in ordered)
        {
            if (type.IsProduct)
            {
                // product struct は reflection 登録しない(POD 宣言=レイアウトの単一真実)。代わりに
                // HeaderTool が計算したレイアウトをコンパイラで検証する(ズレたらビルドが割れる)。
                if (productLayouts != null && productLayouts.TryGetValue(type.Name, out ProductTypeLayout? layout))
                {
                    string qualified = "::" + string.Join("::", type.NamespaceStack.Append(type.Name));
                    builder.AppendLine();
                    builder.AppendLine($"static_assert(sizeof({qualified}) == {layout.Size}, \"product layout drift: {type.Name}\");");
                    builder.AppendLine($"static_assert(alignof({qualified}) == {layout.Align}, \"product layout drift: {type.Name}\");");
                    foreach (ProductFieldLayout field in layout.Fields)
                    {
                        builder.AppendLine(
                            $"static_assert(offsetof({qualified}, {field.Name}) == {field.Offset}, \"product layout drift: {type.Name}.{field.Name}\");");
                    }
                }
                continue;
            }

            builder.AppendLine();

            if (type.Kind == ReflectedTypeKind.Enum)
            {
                string qualifiedName = "::" + string.Join("::", type.NamespaceStack.Append(type.Name));
                builder.AppendLine($"ZEN_BEGIN_REFLECT_ENUM_NAMED({qualifiedName}, {type.Name})");
                foreach (ReflectedEnumEntry entry in type.EnumEntries)
                {
                    builder.AppendLine($"\tZEN_REFLECT_ENUM_VALUE({entry.Name})");
                }
                builder.AppendLine($"ZEN_END_REFLECT_ENUM({qualifiedName})");
                continue;
            }

            foreach (string ns in type.NamespaceStack)
            {
                builder.AppendLine($"namespace {ns}");
                builder.AppendLine("{");
            }

            string beginMacro = type.Kind == ReflectedTypeKind.Class ? "ZEN_BEGIN_REFLECT_CLASS" : "ZEN_BEGIN_REFLECT_STRUCT";
            builder.AppendLine($"{beginMacro}({type.Name})");
            if (type.BaseName.Length > 0)
            {
                // 基底がリフレクト済みでなければTrySetSuperが何もしないだけなので、常に出してよい。
                builder.AppendLine($"\tZEN_REFLECT_SUPER({type.BaseName})");
            }
            foreach (string required in type.RequiredComponents)
            {
                builder.AppendLine($"\tZEN_REFLECT_REQUIRE({required})");
            }
            if (type.DisallowMultiple)
            {
                builder.AppendLine("\tZEN_REFLECT_DISALLOW_MULTIPLE()");
            }
            if (type.AddComponentMenu != null)
            {
                builder.AppendLine($"\tZEN_REFLECT_ADD_COMPONENT_MENU(u8\"{type.AddComponentMenu.Replace("\\", "\\\\").Replace("\"", "\\\"")}\")");
            }
            foreach (ReflectedProperty property in type.Properties)
            {
                // ビットフィールド(bool : 1)は offsetof が使えないので、位置を実測する専用マクロで登録する。
                string macro = property.IsBitField ? "ZEN_REFLECT_BITFIELD" : "ZEN_REFLECT_FIELD";
                if (property.Attributes.Count == 0)
                {
                    builder.AppendLine($"\t{macro}({property.Name})");
                }
                else
                {
                    string flags = string.Join(" | ", property.Attributes.Select(a => $"::zen::ReflectedFieldFlags::{a}"));
                    builder.AppendLine($"\t{macro}_FLAGS({property.Name}, {flags})");
                }
                if (property.SetterName != null)
                {
                    // 直前の AddField へ「正しい書き込み口」を付ける(HeaderTool が規約 `Set`+名前 で自動紐づけ)。
                    builder.AppendLine($"	ZEN_REFLECT_FIELD_SETTER({property.Name}, {property.SetterName})");
                }
                if (property.EditCondition != null)
                {
                    // 直前の AddField に編集条件(同じ型の bool フィールド名)を付ける。SchemaDump → エディタが編集可否 / 埋め込みトグルに使う。
                    builder.AppendLine($"\tZEN_REFLECT_FIELD_EDIT_CONDITION({property.Name}, u8\"{property.EditCondition}\")");
                }
                if (property.EditorMeta is { Count: > 0 } editorMeta)
                {
                    // 直前の AddField にエディタ向けの属性(キーと値の組の並び)を付ける。SchemaDump の "meta" → エディタの Property.Meta。
                    string pairs = string.Join(", ", editorMeta.Select(m => $"u8\"{m.Key}\", u8\"{m.Value}\""));
                    builder.AppendLine($"	ZEN_REFLECT_FIELD_EDITOR_META({property.Name}, {pairs})");
                }
                if (property.Aliases.Count > 0)
                {
                    // 直前の AddField に alias 表を付ける(ZNPROPERTY(Alias = 旧名)→ SchemaDump → エディタの読み互換)。
                    string aliases = string.Join(", ", property.Aliases.Select(a => $"u8\"{a}\""));
                    builder.AppendLine($"\tZEN_REFLECT_FIELD_ALIASES({property.Name}, {aliases})");
                }
            }
            foreach (string function in type.Functions)
            {
                builder.AppendLine($"\tZEN_REFLECT_FUNCTION({function})");
            }
            builder.AppendLine($"ZEN_END_REFLECT({type.Name})");

            foreach (string _ in type.NamespaceStack)
            {
                builder.AppendLine("}");
            }
        }

        return builder.ToString();
    }

    /**
     * `<Module>.products.generated.h`(Public 配下)を生成する。ProductTraits<T> 特殊化
     * (kVersion=レイアウトハッシュ / kSize)を提供し、ランタイムの View::Open が照合する。
     * C# ProductWriter(schema.json 経由生成)と同じ値が焼かれる=不一致は Open 失敗 → 再 cook。
     */
    public static string GenerateProductsHeader(
        string moduleDir, List<ReflectedType> types, Dictionary<string, ProductTypeLayout> layouts)
    {
        var products = types.Where(t => t.IsProduct)
            .OrderBy(t => t.Name, StringComparer.Ordinal)
            .ToList();

        var builder = new StringBuilder(4 * 1024);
        builder.AppendLine("// このファイルはZenHeaderToolによって自動生成されています。手で編集しないでください。");
        builder.AppendLine("// 再生成: ZenHeaderTool <SourcesRoot>");
        builder.AppendLine("#pragma once");
        builder.AppendLine("#include <ZnAsset/ProductBlob.h>");
        foreach (string include in products.Select(t => MakeInclude(moduleDir, t.HeaderPath)).Distinct())
        {
            builder.AppendLine(include);
        }
        builder.AppendLine();
        builder.AppendLine("namespace zen");
        builder.AppendLine("{");
        foreach (ReflectedType type in products)
        {
            ProductTypeLayout layout = layouts[type.Name];
            string qualified = "::" + string.Join("::", type.NamespaceStack.Append(type.Name));
            builder.AppendLine($"\ttemplate<> struct ProductTraits<{qualified}> final");
            builder.AppendLine("\t{");
            builder.AppendLine($"\t\tstatic constexpr uint32_t kVersion{{ 0x{layout.Version:X8}u }};");
            builder.AppendLine($"\t\tstatic constexpr uint32_t kSize{{ {layout.Size}u }};");
            builder.AppendLine($"\t\tstatic constexpr uint32_t kTypeKey{{ 0x{layout.TypeKey:X8}u }}; // FNV-1a(完全修飾名)。IPC ルーティング等の型識別");
            builder.AppendLine("\t};");
        }
        builder.AppendLine("}");
        return builder.ToString();
    }

    /** ヘッダのincludeパスを作る。Public配下は <...>(モジュール公開パス)、Private配下は生成先からの相対。 */
    private static string MakeInclude(string moduleDir, string headerPath)
    {
        string publicDir = Path.Combine(moduleDir, "Public");
        string privateDir = Path.Combine(moduleDir, "Private");

        string fullHeader = Path.GetFullPath(headerPath);
        if (fullHeader.StartsWith(Path.GetFullPath(publicDir), StringComparison.OrdinalIgnoreCase))
        {
            string relative = Path.GetRelativePath(publicDir, fullHeader).Replace('\\', '/');
            return $"#include <{relative}>";
        }

        // Private配下: 生成ファイルはPrivate直下に置かれるので、そこからの相対include。
        string relativeFromPrivate = Path.GetRelativePath(privateDir, fullHeader).Replace('\\', '/');
        return $"#include \"{relativeFromPrivate}\"";
    }
}
