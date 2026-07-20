using System.Linq;
using System.Text;
using Microsoft.CodeAnalysis;
using Microsoft.CodeAnalysis.Text;

namespace ZenManaged.SourceGen;

/// <summary>
/// ZScript 派生型(public・非抽象・非ネスト)を検出し、<c>ZenManaged.Generated.ScriptRegistration</c> を生成する:
///  - CreateDescriptors(): 型ごとの ScriptTypeDescriptor(生成 Create/Apply/schema writer)
///  - Apply_*: ZTBS bag → メンバ適用(reflection 版 ReflectionScriptSupport.Convert と同一意味論)
///  - WriteRecord_*: schema JSON v1 の record(既定値は new T() から読む)+参照 enum/ユーザー struct
/// スクリプトが 0 件でも空の登録を生成する(ScriptHost の well-known lookup がフォールバックに落ちない)。
/// 意味論の凍結: 変換規則を変えるときは ReflectionScriptSupport(フォールバック)と両方直すこと。
/// </summary>
[Generator]
public sealed class ScriptRegistrationGenerator : IIncrementalGenerator
{
    public void Initialize(IncrementalGeneratorInitializationContext context)
    {
        // スクリプトアセンブリは小さい(数十型)ので、コンパイル全体からの走査で十分。
        context.RegisterSourceOutput(context.CompilationProvider, static (productionContext, compilation) =>
        {
            try
            {
                string source = Emitter.Emit(compilation);
                productionContext.AddSource("ZenScriptRegistration.g.cs", SourceText.From(source, Encoding.UTF8));
            }
            catch (Exception e)
            {
                productionContext.ReportDiagnostic(Diagnostic.Create(
                    new DiagnosticDescriptor("ZENSG001", "Script registration generation failed",
                        "ZenManaged.SourceGen failed: {0}", "ZenManaged", DiagnosticSeverity.Warning, true),
                    Location.None, e.Message));
            }
        });
    }
}

internal static class Emitter
{
    // ===== モデル =====

    private enum Kind
    {
        Bool, Int, Long, Float, Double, String, Vector3, Quaternion, Color, ResourceRef, Enum, UserStruct,
    }

    private sealed class TypeRef
    {
        public Kind Kind;
        public string FullName = "";           // Enum/UserStruct のとき(schema の type 参照名。C# コードは CodeName)
        public string CodeName = "";           // global:: 付き完全名(Enum/UserStruct)
        public uint ResourceTypeId;            // ResourceRef のとき(T.Kind 由来。0 = 型なし=schema 非表示)
        public string? AssetMarkerCodeName;    // SoftResourceRef<T> のとき: T の global:: 付き名(null = 型なし ResourceRef)
    }

    private sealed class Member
    {
        public string Name = "";
        public TypeRef? Element; // 非 null = 配列/List(Type は要素)
        public TypeRef Type = new();
        public bool IsArray;     // Element != null のとき: T[](false なら List<T>)
        public bool IsProperty;
    }

    private sealed class Record
    {
        public string FullName = "";
        public string CodeName = "";
        public List<Member> Members = new();
    }

    private sealed class EnumModel
    {
        public string FullName = "";
        public List<(string Name, long Value)> Values = new();
    }

    // ===== 走査 =====

    public static string Emit(Compilation compilation)
    {
        INamedTypeSymbol? zscript = compilation.GetTypeByMetadataName("ZenManaged.ZScript");
        var scripts = new List<Record>();
        var structs = new SortedDictionary<string, Record>(StringComparer.Ordinal);
        var enums = new SortedDictionary<string, EnumModel>(StringComparer.Ordinal);
        var referencedByScript = new List<List<string>>();

        // SoftResourceRef<T> の resourceTypeId 解決用: ResourceKind のメンバ名→定数値(マーカー名は ResourceKind と一致させる規約)。
        var assetKinds = new Dictionary<string, uint>(StringComparer.Ordinal);
        INamedTypeSymbol? assetKindEnum = compilation.GetTypeByMetadataName("ZenManaged.ResourceKind");
        if (assetKindEnum != null)
        {
            foreach (ISymbol member in assetKindEnum.GetMembers())
            {
                if (member is IFieldSymbol { HasConstantValue: true } field)
                {
                    assetKinds[field.Name] = System.Convert.ToUInt32(field.ConstantValue);
                }
            }
        }

        if (zscript != null)
        {
            var scriptSymbols = new List<INamedTypeSymbol>();
            CollectScriptTypes(compilation.Assembly.GlobalNamespace, zscript, scriptSymbols);
            scriptSymbols.Sort((a, b) => string.CompareOrdinal(a.ToDisplayString(), b.ToDisplayString()));
            foreach (INamedTypeSymbol symbol in scriptSymbols)
            {
                var referenced = new List<string>();
                var record = new Record
                {
                    FullName = symbol.ToDisplayString(),
                    CodeName = symbol.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat),
                };
                CollectMembers(symbol, zscript, record.Members, structs, enums, referenced, assetKinds);
                scripts.Add(record);
                referencedByScript.Add(referenced);
            }
        }

        return EmitSource(scripts, referencedByScript, structs, enums);
    }

    private static void CollectScriptTypes(INamespaceSymbol ns, INamedTypeSymbol zscript, List<INamedTypeSymbol> into)
    {
        foreach (INamespaceOrTypeSymbol member in ns.GetMembers())
        {
            if (member is INamespaceSymbol nested)
            {
                CollectScriptTypes(nested, zscript, into);
            }
            else if (member is INamedTypeSymbol type
                && type.TypeKind == TypeKind.Class
                && !type.IsAbstract
                && type.DeclaredAccessibility == Accessibility.Public
                && type.ContainingType == null // ネスト型は identity(FullName の '+')が別規約のため非対応
                && DerivesFrom(type, zscript))
            {
                into.Add(type);
            }
        }
    }

    private static bool DerivesFrom(INamedTypeSymbol type, INamedTypeSymbol baseType)
    {
        for (INamedTypeSymbol? current = type.BaseType; current != null; current = current.BaseType)
        {
            if (SymbolEqualityComparer.Default.Equals(current, baseType))
            {
                return true;
            }
        }
        return false;
    }

    /// <summary>
    /// メンバ(フィールド→プロパティの順、派生→基底、ZScript 手前まで)を収集する。
    /// スクリプト(stopBefore != null)は <see cref="ZnPropertyAttribute"/> 付きの public メンバだけ
    /// (strict opt-in・reflection 版と 1:1)。ユーザー struct(stopBefore == null)は全 public。
    /// </summary>
    private static void CollectMembers(
        INamedTypeSymbol type, INamedTypeSymbol? stopBefore, List<Member> into,
        SortedDictionary<string, Record> structs, SortedDictionary<string, EnumModel> enums, List<string> referenced,
        Dictionary<string, uint> assetKinds)
    {
        bool requireAttribute = stopBefore != null;
        var chain = new List<INamedTypeSymbol>();
        for (INamedTypeSymbol? current = type;
            current != null && (stopBefore == null || !SymbolEqualityComparer.Default.Equals(current, stopBefore));
            current = current.BaseType)
        {
            if (current.SpecialType == SpecialType.System_Object || current.SpecialType == SpecialType.System_ValueType)
            {
                break;
            }
            chain.Add(current);
        }

        foreach (INamedTypeSymbol link in chain)
        {
            foreach (ISymbol member in link.GetMembers())
            {
                if (member is IFieldSymbol { DeclaredAccessibility: Accessibility.Public, IsStatic: false,
                        IsConst: false, IsReadOnly: false, IsImplicitlyDeclared: false } field
                    && (!requireAttribute || HasZnProperty(field)))
                {
                    AddMember(field.Name, field.Type, field, isProperty: false, into, structs, enums, referenced, assetKinds);
                }
            }
        }
        foreach (INamedTypeSymbol link in chain)
        {
            foreach (ISymbol member in link.GetMembers())
            {
                if (member is IPropertySymbol { DeclaredAccessibility: Accessibility.Public, IsStatic: false,
                        IsIndexer: false } property
                    && property.GetMethod is { DeclaredAccessibility: Accessibility.Public }
                    && property.SetMethod is { DeclaredAccessibility: Accessibility.Public }
                    && (!requireAttribute || HasZnProperty(property)))
                {
                    AddMember(property.Name, property.Type, property, isProperty: true, into, structs, enums, referenced, assetKinds);
                }
            }
        }
    }

    private static bool HasZnProperty(ISymbol symbol)
    {
        foreach (AttributeData attribute in symbol.GetAttributes())
        {
            if (attribute.AttributeClass?.ToDisplayString() == "ZenManaged.ZnPropertyAttribute")
            {
                return true;
            }
        }
        return false;
    }

    private static void AddMember(
        string name, ITypeSymbol memberType, ISymbol declaring, bool isProperty, List<Member> into,
        SortedDictionary<string, Record> structs, SortedDictionary<string, EnumModel> enums, List<string> referenced,
        Dictionary<string, uint> assetKinds)
    {
        (ITypeSymbol effective, bool isVector, bool isArray) = Unwrap(memberType);
        TypeRef? typeRef = Classify(effective, declaring, structs, enums, referenced, assetKinds);
        if (typeRef == null)
        {
            return; // 未対応型(uint/参照型クラス等)は schema/apply とも出さない(reflection 版と同じ既定維持)
        }
        var member = new Member { Name = name, IsProperty = isProperty };
        if (isVector)
        {
            member.Element = typeRef;
            member.IsArray = isArray;
        }
        else
        {
            member.Type = typeRef;
        }
        into.Add(member);
    }

    private static (ITypeSymbol Effective, bool IsVector, bool IsArray) Unwrap(ITypeSymbol type)
    {
        if (type is IArrayTypeSymbol { Rank: 1 } array)
        {
            return (array.ElementType, true, true);
        }
        if (type is INamedTypeSymbol { IsGenericType: true } named
            && named.ConstructedFrom.ToDisplayString() == "System.Collections.Generic.List<T>")
        {
            return (named.TypeArguments[0], true, false);
        }
        return (type, false, false);
    }

    private static TypeRef? Classify(
        ITypeSymbol type, ISymbol declaring,
        SortedDictionary<string, Record> structs, SortedDictionary<string, EnumModel> enums, List<string> referenced,
        Dictionary<string, uint> assetKinds)
    {
        switch (type.SpecialType)
        {
            case SpecialType.System_Boolean: return new TypeRef { Kind = Kind.Bool };
            case SpecialType.System_Int32: return new TypeRef { Kind = Kind.Int };
            case SpecialType.System_Int64: return new TypeRef { Kind = Kind.Long };
            case SpecialType.System_Single: return new TypeRef { Kind = Kind.Float };
            case SpecialType.System_Double: return new TypeRef { Kind = Kind.Double };
            case SpecialType.System_String: return new TypeRef { Kind = Kind.String };
        }
        // 型付き SoftResourceRef<T>: T.Kind(= ResourceKind のマーカー名)から resourceTypeId を解決。
        if (type is INamedTypeSymbol { IsGenericType: true } generic
            && generic.ConstructedFrom.ToDisplayString() == "ZenManaged.SoftResourceRef<T>")
        {
            ITypeSymbol marker = generic.TypeArguments[0];
            assetKinds.TryGetValue(marker.Name, out uint resourceTypeId);
            return new TypeRef
            {
                Kind = Kind.ResourceRef,
                ResourceTypeId = resourceTypeId,
                AssetMarkerCodeName = marker.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat),
            };
        }
        string fullName = type.ToDisplayString();
        switch (fullName)
        {
            case "System.Numerics.Vector3": return new TypeRef { Kind = Kind.Vector3 };
            case "System.Numerics.Quaternion": return new TypeRef { Kind = Kind.Quaternion };
            case "ZenManaged.Color": return new TypeRef { Kind = Kind.Color };
            // 型なし ResourceRef: 低レベル専用(schema 非露出=ResourceTypeId 0)。apply は型なしで通す。
            case "ZenManaged.ResourceRef":
                return new TypeRef { Kind = Kind.ResourceRef };
        }
        string codeName = type.ToDisplayString(SymbolDisplayFormat.FullyQualifiedFormat);
        if (type.TypeKind == TypeKind.Enum && type is INamedTypeSymbol enumType)
        {
            if (!enums.ContainsKey(fullName))
            {
                var model = new EnumModel { FullName = fullName };
                foreach (ISymbol member in enumType.GetMembers())
                {
                    if (member is IFieldSymbol { HasConstantValue: true } field)
                    {
                        model.Values.Add((field.Name, ToInt64(field.ConstantValue!)));
                    }
                }
                // Enum.GetValues と同じ並び(基底整数の符号なし2進値の昇順)。
                model.Values.Sort((a, b) => unchecked((ulong)a.Value).CompareTo(unchecked((ulong)b.Value)));
                enums[fullName] = model;
            }
            referenced.Add(fullName);
            return new TypeRef { Kind = Kind.Enum, FullName = fullName, CodeName = codeName };
        }
        if (IsUserStruct(type))
        {
            if (!structs.ContainsKey(fullName))
            {
                var record = new Record { FullName = fullName, CodeName = codeName };
                structs[fullName] = record; // 先に登録(自己参照/相互参照の無限再帰防止)
                CollectMembers((INamedTypeSymbol)type, stopBefore: null, record.Members, structs, enums, referenced, assetKinds);
            }
            referenced.Add(fullName);
            return new TypeRef { Kind = Kind.UserStruct, FullName = fullName, CodeName = codeName };
        }
        return null;
    }

    private static bool IsUserStruct(ITypeSymbol type)
        => type.TypeKind == TypeKind.Struct && !type.IsRefLikeType
            && !(type is INamedTypeSymbol { IsGenericType: true } g && g.ConstructedFrom.ToDisplayString() == "ZenManaged.SoftResourceRef<T>")
            && type.AllInterfaces.All(static i => i.ToDisplayString() != "ZenManaged.IResourceType") // マーカー型を除外
            && type.ContainingNamespace?.ToDisplayString().StartsWith("System", StringComparison.Ordinal) != true;

    private static long ToInt64(object value) => System.Convert.ToInt64(value);

    /// <summary>SchemaExport.Fnv1a32 と同一(char 単位)。schema の型 id。</summary>
    private static uint Fnv1a32(string text)
    {
        uint hash = 2166136261u;
        foreach (char c in text)
        {
            hash = (hash ^ c) * 16777619u;
        }
        return hash;
    }

    private static string Mangle(string fullName)
    {
        var sb = new StringBuilder(fullName.Length);
        foreach (char c in fullName)
        {
            sb.Append(char.IsLetterOrDigit(c) ? c : '_');
        }
        return sb.ToString();
    }

    // ===== 出力 =====

    private static string EmitSource(
        List<Record> scripts, List<List<string>> referencedByScript,
        SortedDictionary<string, Record> structs, SortedDictionary<string, EnumModel> enums)
    {
        var sb = new StringBuilder(16 * 1024);
        sb.AppendLine("// <auto-generated>");
        sb.AppendLine("// ZenManaged.SourceGen: ZScript 派生型の登録/プロパティ適用/schema 出力(reflection-free)。");
        sb.AppendLine("// </auto-generated>");
        sb.AppendLine("#nullable enable");
        sb.AppendLine("namespace ZenManaged.Generated;");
        sb.AppendLine();
        sb.AppendLine("public static class ScriptRegistration");
        sb.AppendLine("{");
        sb.AppendLine("    public static global::ZenManaged.ScriptTypeDescriptor[] CreateDescriptors() => new global::ZenManaged.ScriptTypeDescriptor[]");
        sb.AppendLine("    {");
        for (int i = 0; i < scripts.Count; i++)
        {
            Record script = scripts[i];
            sb.AppendLine("        new global::ZenManaged.ScriptTypeDescriptor");
            sb.AppendLine("        {");
            sb.AppendLine($"            TypeName = \"{script.FullName}\",");
            sb.AppendLine($"            Create = static () => new {script.CodeName}(),");
            sb.AppendLine($"            Apply = static (script, bag) => Apply_{i}(({script.CodeName})script, bag),");
            sb.AppendLine($"            WriteSchemaRecord = WriteRecord_{i},");
            sb.AppendLine($"            SchemaReferencedTypes = s_referenced{i},");
            sb.AppendLine("        },");
        }
        sb.AppendLine("    };");
        sb.AppendLine();

        for (int i = 0; i < scripts.Count; i++)
        {
            var unique = new List<string>();
            foreach (string name in referencedByScript[i])
            {
                if (!unique.Contains(name))
                {
                    unique.Add(name);
                }
            }
            sb.AppendLine($"    private static readonly global::System.Collections.Generic.KeyValuePair<string, global::System.Action<global::System.Text.Json.Utf8JsonWriter>>[] s_referenced{i} = new global::System.Collections.Generic.KeyValuePair<string, global::System.Action<global::System.Text.Json.Utf8JsonWriter>>[]");
            sb.AppendLine("    {");
            foreach (string name in unique)
            {
                sb.AppendLine($"        new(\"{name}\", WriteReferenced_{Mangle(name)}),");
            }
            sb.AppendLine("    };");
        }
        sb.AppendLine();

        for (int i = 0; i < scripts.Count; i++)
        {
            EmitApplyMethod(sb, $"Apply_{i}", scripts[i]);
            EmitRecordWriter(sb, $"WriteRecord_{i}", scripts[i], superName: "EntityComponent", structs);
        }
        foreach (Record structRecord in structs.Values)
        {
            EmitStructReader(sb, structRecord);
            EmitRecordWriter(sb, $"WriteReferenced_{Mangle(structRecord.FullName)}", structRecord, superName: null, structs);
        }
        foreach (EnumModel enumModel in enums.Values)
        {
            EmitEnumWriter(sb, enumModel);
        }

        sb.AppendLine("}");
        return sb.ToString();
    }

    // ----- Apply(bag → メンバ。変換不能は既定のまま=reflection 版と同一意味論) -----

    private static void EmitApplyMethod(StringBuilder sb, string methodName, Record record)
    {
        sb.AppendLine($"    private static void {methodName}({record.CodeName} s, global::System.Collections.Generic.Dictionary<string, object?> bag)");
        sb.AppendLine("    {");
        int local = 0;
        foreach (Member member in record.Members)
        {
            EmitMemberApply(sb, member, ref local);
        }
        sb.AppendLine("    }");
        sb.AppendLine();
    }

    private static void EmitMemberApply(StringBuilder sb, Member member, ref int local)
    {
        string v = $"v{local}";
        string t = $"t{local}";
        local++;
        if (member.Element is { } element)
        {
            string elementCs = ElementCsType(element);
            sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.AsList({v}) is {{ }} {t})");
            sb.AppendLine("        {");
            if (member.IsArray)
            {
                sb.AppendLine($"            var r{local} = new {elementCs}[{t}.Count];");
                sb.AppendLine($"            for (int i{local} = 0; i{local} < {t}.Count; i{local}++) {{ r{local}[i{local}] = {ElementConvertExpr(element, $"{t}[i{local}]")}; }}");
            }
            else
            {
                sb.AppendLine($"            var r{local} = new global::System.Collections.Generic.List<{elementCs}>({t}.Count);");
                sb.AppendLine($"            foreach (object? e{local} in {t}) {{ r{local}.Add({ElementConvertExpr(element, $"e{local}")}); }}");
            }
            sb.AppendLine($"            s.{member.Name} = r{local};");
            sb.AppendLine("        }");
            local++;
            return;
        }
        switch (member.Type.Kind)
        {
            case Kind.Bool:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetBool({v}, out bool {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Int:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetInt({v}, out int {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Long:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetLong({v}, out long {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Float:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetFloat({v}, out float {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Double:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetDouble({v}, out double {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.String:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && {v} is string {t}) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Vector3:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetVector3({v}, out global::System.Numerics.Vector3 {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Quaternion:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetQuaternion({v}, out global::System.Numerics.Quaternion {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.Color:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetColor({v}, out global::ZenManaged.Color {t})) {{ s.{member.Name} = {t}; }}");
                break;
            case Kind.ResourceRef:
                if (member.Type.AssetMarkerCodeName is { } marker)
                {
                    sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetSoftResourceRef<{marker}>({v}, out global::ZenManaged.SoftResourceRef<{marker}> {t})) {{ s.{member.Name} = {t}; }}");
                }
                else
                {
                    sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetResourceRef({v}, out global::ZenManaged.ResourceRef {t})) {{ s.{member.Name} = {t}; }}");
                }
                break;
            case Kind.Enum:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.TryGetLong({v}, out long {t})) {{ s.{member.Name} = ({member.Type.CodeName}){t}; }}");
                break;
            case Kind.UserStruct:
                sb.AppendLine($"        if (bag.TryGetValue(\"{member.Name}\", out object? {v}) && global::ZenManaged.TaggedConvert.AsBag({v}) is {{ }} {t}) {{ s.{member.Name} = ReadStruct_{Mangle(member.Type.FullName)}({t}); }}");
                break;
        }
    }

    private static string ElementCsType(TypeRef element) => element.Kind switch
    {
        Kind.Bool => "bool",
        Kind.Int => "int",
        Kind.Long => "long",
        Kind.Float => "float",
        Kind.Double => "double",
        Kind.String => "string",
        Kind.Vector3 => "global::System.Numerics.Vector3",
        Kind.Quaternion => "global::System.Numerics.Quaternion",
        Kind.Color => "global::ZenManaged.Color",
        Kind.ResourceRef => element.AssetMarkerCodeName is { } m ? $"global::ZenManaged.SoftResourceRef<{m}>" : "global::ZenManaged.ResourceRef",
        Kind.Enum or Kind.UserStruct => element.CodeName,
        _ => "object",
    };

    /// <summary>要素変換式(変換不能は既定値=位置保持。ConvertElement と同一意味論)。</summary>
    private static string ElementConvertExpr(TypeRef element, string expr) => element.Kind switch
    {
        Kind.Bool => $"global::ZenManaged.TaggedConvert.TryGetBool({expr}, out bool ev) ? ev : default",
        Kind.Int => $"global::ZenManaged.TaggedConvert.TryGetInt({expr}, out int ev) ? ev : default",
        Kind.Long => $"global::ZenManaged.TaggedConvert.TryGetLong({expr}, out long ev) ? ev : default",
        Kind.Float => $"global::ZenManaged.TaggedConvert.TryGetFloat({expr}, out float ev) ? ev : default",
        Kind.Double => $"global::ZenManaged.TaggedConvert.TryGetDouble({expr}, out double ev) ? ev : default",
        Kind.String => $"{expr} is string ev ? ev : string.Empty",
        Kind.Vector3 => $"global::ZenManaged.TaggedConvert.TryGetVector3({expr}, out global::System.Numerics.Vector3 ev) ? ev : default",
        Kind.Quaternion => $"global::ZenManaged.TaggedConvert.TryGetQuaternion({expr}, out global::System.Numerics.Quaternion ev) ? ev : global::System.Numerics.Quaternion.Identity",
        Kind.Color => $"global::ZenManaged.TaggedConvert.TryGetColor({expr}, out global::ZenManaged.Color ev) ? ev : default",
        Kind.ResourceRef => element.AssetMarkerCodeName is { } m
            ? $"global::ZenManaged.TaggedConvert.TryGetSoftResourceRef<{m}>({expr}, out global::ZenManaged.SoftResourceRef<{m}> ev) ? ev : default"
            : $"global::ZenManaged.TaggedConvert.TryGetResourceRef({expr}, out global::ZenManaged.ResourceRef ev) ? ev : default",
        Kind.Enum => $"global::ZenManaged.TaggedConvert.TryGetLong({expr}, out long ev) ? ({element.CodeName})ev : default",
        Kind.UserStruct => $"global::ZenManaged.TaggedConvert.AsBag({expr}) is {{ }} eb ? ReadStruct_{Mangle(element.FullName)}(eb) : new {element.CodeName}()",
        _ => "default!",
    };

    private static void EmitStructReader(StringBuilder sb, Record record)
    {
        sb.AppendLine($"    private static {record.CodeName} ReadStruct_{Mangle(record.FullName)}(global::System.Collections.Generic.Dictionary<string, object?> bag)");
        sb.AppendLine("    {");
        sb.AppendLine($"        var s = new {record.CodeName}();");
        int local = 0;
        foreach (Member member in record.Members)
        {
            // reflection 版の struct 適用はフィールドのみ(プロパティは schema にだけ出る)。同じ意味論を保つ。
            if (!member.IsProperty)
            {
                EmitMemberApply(sb, member, ref local);
            }
        }
        sb.AppendLine("        return s;");
        sb.AppendLine("    }");
        sb.AppendLine();
    }

    // ----- schema record(SchemaExport.WriteRecord/WriteField と同一の JSON) -----

    private static void EmitRecordWriter(
        StringBuilder sb, string methodName, Record record, string? superName, SortedDictionary<string, Record> structs)
    {
        sb.AppendLine($"    private static void {methodName}(global::System.Text.Json.Utf8JsonWriter writer)");
        sb.AppendLine("    {");
        sb.AppendLine($"        var d = new {record.CodeName}();");
        sb.AppendLine("        writer.WriteStartObject();");
        sb.AppendLine($"        writer.WriteString(\"name\", \"{record.FullName}\");");
        sb.AppendLine($"        writer.WriteNumber(\"id\", {Fnv1a32(record.FullName)}u);");
        sb.AppendLine("        writer.WriteString(\"category\", \"record\");");
        if (superName != null)
        {
            sb.AppendLine($"        writer.WriteString(\"super\", \"{superName}\");");
        }
        sb.AppendLine("        writer.WriteBoolean(\"constructible\", true);");
        sb.AppendLine("        writer.WriteStartArray(\"fields\");");
        foreach (Member member in record.Members)
        {
            EmitFieldWrite(sb, member, structs);
        }
        sb.AppendLine("        writer.WriteEndArray();");
        sb.AppendLine("        writer.WriteEndObject();");
        sb.AppendLine("    }");
        sb.AppendLine();
    }

    private static void EmitFieldWrite(StringBuilder sb, Member member, SortedDictionary<string, Record> structs)
    {
        if (member.Element is { } element)
        {
            if (SchemaDesc(element) is not { } elementDesc)
            {
                return; // 要素が schema 非対応(ResourceRef の属性なし等)なら出さない
            }
            sb.AppendLine("        writer.WriteStartObject();");
            sb.AppendLine($"        writer.WriteString(\"name\", \"{member.Name}\");");
            sb.AppendLine("        writer.WriteString(\"kind\", \"Vector\");");
            sb.AppendLine("        writer.WriteStartObject(\"element\");");
            EmitTypeDesc(sb, elementDesc);
            sb.AppendLine("        writer.WriteEndObject();");
            sb.AppendLine("        writer.WriteEndObject();");
            return;
        }
        if (SchemaDesc(member.Type) is not { } desc)
        {
            return;
        }
        sb.AppendLine("        writer.WriteStartObject();");
        sb.AppendLine($"        writer.WriteString(\"name\", \"{member.Name}\");");
        EmitTypeDesc(sb, desc);
        EmitDefaultWrite(sb, member, structs);
        sb.AppendLine("        writer.WriteEndObject();");
    }

    private static (string Kind, string? TypeName, uint ResourceTypeId)? SchemaDesc(TypeRef type) => type.Kind switch
    {
        Kind.Bool => ("Bool", null, 0u),
        Kind.Int => ("Int32", null, 0u),
        Kind.Long => ("Int64", null, 0u),
        Kind.Float => ("Float", null, 0u),
        Kind.Double => ("Double", null, 0u),
        Kind.String => ("String", null, 0u),
        Kind.Vector3 => ("Struct", "Vector3f", 0u),
        Kind.Quaternion => ("Struct", "Quaternion", 0u),
        Kind.Color => ("Struct", "LinearColor", 0u),
        Kind.ResourceRef => type.ResourceTypeId != 0 ? ("ResourceRef", null, type.ResourceTypeId) : null,
        Kind.Enum => ("Enum", type.FullName, 0u),
        Kind.UserStruct => ("Struct", type.FullName, 0u),
        _ => null,
    };

    private static void EmitTypeDesc(StringBuilder sb, (string Kind, string? TypeName, uint ResourceTypeId) desc)
    {
        sb.AppendLine($"        writer.WriteString(\"kind\", \"{desc.Kind}\");");
        if (desc.TypeName != null)
        {
            sb.AppendLine($"        writer.WriteString(\"type\", \"{desc.TypeName}\");");
        }
        if (desc.ResourceTypeId != 0)
        {
            sb.AppendLine($"        writer.WriteNumber(\"resourceTypeId\", {desc.ResourceTypeId}u);");
        }
    }

    private static void EmitDefaultWrite(StringBuilder sb, Member member, SortedDictionary<string, Record> structs)
    {
        string m = $"d.{member.Name}";
        switch (member.Type.Kind)
        {
            case Kind.Bool: sb.AppendLine($"        writer.WriteBoolean(\"default\", {m});"); break;
            case Kind.Int:
            case Kind.Long:
            case Kind.Float:
            case Kind.Double: sb.AppendLine($"        writer.WriteNumber(\"default\", {m});"); break;
            case Kind.Vector3:
                sb.AppendLine("        writer.WriteStartObject(\"default\");");
                sb.AppendLine($"        writer.WriteNumber(\"_x\", {m}.X); writer.WriteNumber(\"_y\", {m}.Y); writer.WriteNumber(\"_z\", {m}.Z);");
                sb.AppendLine("        writer.WriteEndObject();");
                break;
            case Kind.Quaternion:
                sb.AppendLine("        writer.WriteStartObject(\"default\");");
                sb.AppendLine($"        writer.WriteNumber(\"_x\", {m}.X); writer.WriteNumber(\"_y\", {m}.Y);");
                sb.AppendLine($"        writer.WriteNumber(\"_z\", {m}.Z); writer.WriteNumber(\"_w\", {m}.W);");
                sb.AppendLine("        writer.WriteEndObject();");
                break;
            case Kind.Color:
                sb.AppendLine("        writer.WriteStartObject(\"default\");");
                sb.AppendLine($"        writer.WriteNumber(\"_r\", {m}.R); writer.WriteNumber(\"_g\", {m}.G);");
                sb.AppendLine($"        writer.WriteNumber(\"_b\", {m}.B); writer.WriteNumber(\"_a\", {m}.A);");
                sb.AppendLine("        writer.WriteEndObject();");
                break;
            case Kind.Enum:
                sb.AppendLine($"        writer.WriteNumber(\"default\", (long){m});");
                break;
            case Kind.UserStruct:
                // ユーザー struct の既定はスカラーのサブフィールドだけを出す(SchemaExport.WriteDefault と同形)。
                sb.AppendLine("        writer.WriteStartObject(\"default\");");
                foreach (Member sub in StructScalarFields(member.Type, structs))
                {
                    string sm = $"{m}.{sub.Name}";
                    if (sub.Type.Kind == Kind.Bool)
                    {
                        sb.AppendLine($"        writer.WriteBoolean(\"{sub.Name}\", {sm});");
                    }
                    else
                    {
                        sb.AppendLine($"        writer.WriteNumber(\"{sub.Name}\", {sm});");
                    }
                }
                sb.AppendLine("        writer.WriteEndObject();");
                break;
            // String/ResourceRef は default を出さない(空/None が正)。
        }
    }

    /// <summary>struct 既定値のサブフィールド列挙(EmitDefaultWrite 専用。フィールドのみ・スカラーのみ)。</summary>
    private static IEnumerable<Member> StructScalarFields(TypeRef structType, SortedDictionary<string, Record> structs)
    {
        if (structs.TryGetValue(structType.FullName, out Record? record))
        {
            foreach (Member member in record.Members)
            {
                if (!member.IsProperty && member.Element == null
                    && member.Type.Kind is Kind.Bool or Kind.Int or Kind.Long or Kind.Float or Kind.Double)
                {
                    yield return member;
                }
            }
        }
    }

    private static void EmitEnumWriter(StringBuilder sb, EnumModel model)
    {
        sb.AppendLine($"    private static void WriteReferenced_{Mangle(model.FullName)}(global::System.Text.Json.Utf8JsonWriter writer)");
        sb.AppendLine("    {");
        sb.AppendLine("        writer.WriteStartObject();");
        sb.AppendLine($"        writer.WriteString(\"name\", \"{model.FullName}\");");
        sb.AppendLine($"        writer.WriteNumber(\"id\", {Fnv1a32(model.FullName)}u);");
        sb.AppendLine("        writer.WriteString(\"category\", \"enum\");");
        sb.AppendLine("        writer.WriteString(\"underlying\", \"Int32\");");
        sb.AppendLine("        writer.WriteStartArray(\"values\");");
        foreach ((string name, long value) in model.Values)
        {
            sb.AppendLine("        writer.WriteStartObject();");
            sb.AppendLine($"        writer.WriteString(\"name\", \"{name}\");");
            sb.AppendLine($"        writer.WriteNumber(\"value\", {value}L);");
            sb.AppendLine("        writer.WriteEndObject();");
        }
        sb.AppendLine("        writer.WriteEndArray();");
        sb.AppendLine("        writer.WriteEndObject();");
        sb.AppendLine("    }");
        sb.AppendLine();
    }
}
