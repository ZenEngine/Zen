using System.Text;
using System.Text.Json;

// schema.json(C++ リフレクションの SchemaDump 出力)から、native コンポーネントの C# ラッパー class を
// 生成する。C++ の super をそのまま class 継承として写し(統一 Component 契約——native/managed の別は
// 公開型に出さない)、フィールドは宣言した class にだけ生成する(基底のフィールドは継承で届く)。
// ラッパーは Entity + TypeId のみの thin class(fake null 無し: 不在時は get=既定値/set=無視)。
// 型/フィールドの追加は C++ 側が真実で、再生成すればここに勝手に生えてくる(境界関数は増えない)。
//
// 使い方: ZenComponentGen --schema <schema.json> --out <NativeComponents.g.cs>

string? schemaPath = null;
string? outPath = null;
for (int i = 0; i < args.Length - 1; ++i)
{
    if (args[i] == "--schema") schemaPath = args[i + 1];
    if (args[i] == "--out") outPath = args[i + 1];
}
if (schemaPath is null || outPath is null)
{
    Console.Error.WriteLine("usage: ZenComponentGen --schema <schema.json> --out <NativeComponents.g.cs>");
    return 1;
}

using JsonDocument document = JsonDocument.Parse(File.ReadAllBytes(schemaPath));
Dictionary<string, JsonElement> typesByName = new();
foreach (JsonElement type in document.RootElement.GetProperty("types").EnumerateArray())
{
    typesByName[type.GetProperty("name").GetString()!] = type;
}

// EntityComponent 派生(自身と ScriptComponent アンカーは除外)だけが生成対象。
bool DerivesFromEntityComponent(JsonElement type)
{
    while (true)
    {
        if (type.GetProperty("name").GetString() == "EntityComponent") return true;
        if (!type.TryGetProperty("super", out JsonElement super)) return false;
        if (!typesByName.TryGetValue(super.GetString()!, out type)) return false;
    }
}

// 生成対象になる型か(EntityComponent 派生・record・除外名でない)。
bool IsGeneratedComponent(string name)
{
    return typesByName.TryGetValue(name, out JsonElement type)
        && type.GetProperty("category").GetString() == "record"
        && name is not ("EntityComponent" or "ScriptComponent")
        && DerivesFromEntityComponent(type);
}

// C# 上の親クラス名(最も近い生成対象の祖先。無ければ統一基底 Component)。
string ResolveParent(JsonElement type)
{
    JsonElement current = type;
    while (current.TryGetProperty("super", out JsonElement super)
        && typesByName.TryGetValue(super.GetString()!, out JsonElement superType))
    {
        string superName = super.GetString()!;
        if (IsGeneratedComponent(superName))
        {
            return superName;
        }
        current = superType;
    }
    return "Component";
}

// この class に生成するフィールド = 自分〜最も近い生成対象祖先(除く)までの宣言フィールド
// (EntityComponent 等の非生成中間のフィールドも取りこぼさない)。基底→派生順。
List<JsonElement> DeclaredFields(JsonElement type)
{
    List<JsonElement> chain = new();
    JsonElement current = type;
    while (true)
    {
        chain.Add(current);
        if (!current.TryGetProperty("super", out JsonElement super)
            || IsGeneratedComponent(super.GetString()!)
            || !typesByName.TryGetValue(super.GetString()!, out current))
        {
            break;
        }
    }
    chain.Reverse();
    List<JsonElement> fields = new();
    foreach (JsonElement link in chain)
    {
        if (link.TryGetProperty("fields", out JsonElement linkFields))
        {
            fields.AddRange(linkFields.EnumerateArray());
        }
    }
    return fields;
}

// C++ HashReflectedName(FNV-1a32)と同一(fieldId/typeId の唯一のハッシュ)。
static uint Fnv1a32(string name)
{
    uint hash = 2166136261u;
    foreach (byte b in Encoding.UTF8.GetBytes(name))
    {
        hash = (hash ^ b) * 16777619u;
    }
    return hash;
}

static string PropertyName(string fieldName)
{
    string trimmed = fieldName.TrimStart('_');
    if (trimmed.Length == 0) trimmed = fieldName;
    string name = char.ToUpperInvariant(trimmed[0]) + trimmed[1..];
    // 基底 Component / 生成 class の固定メンバとの衝突は接尾辞で回避する。
    return name is "Entity" or "TypeId" or "TypeName" or "IsValid" or "Id" ? name + "Field" : name;
}

static string? EnumUnderlyingCs(string underlying) => underlying switch
{
    "Int8" => "sbyte", "UInt8" => "byte", "Int16" => "short", "UInt16" => "ushort",
    "Int32" => "int", "UInt32" => "uint", "Int64" => "long", "UInt64" => "ulong",
    _ => null,
};

// プリミティブ kind → そのまま unmanaged 転送できる C# 型。
static string? PrimitiveCs(string kind) => kind switch
{
    "Int8" => "sbyte", "UInt8" => "byte", "Int16" => "short", "UInt16" => "ushort",
    "Int32" => "int", "UInt32" => "uint", "Int64" => "long", "UInt64" => "ulong",
    "Float" => "float", "Double" => "double",
    _ => null,
};

// C++ 値 struct → レイアウト一致が検証済みの C# ミラー型(サイズは SchemaDump ‐‐with-layout で照合)。
static string? StructCs(string cppType) => cppType switch
{
    "Vector3f" => "System.Numerics.Vector3",  // 12B
    "Quaternion" => "System.Numerics.Quaternion", // 16B
    "LinearColor" => "Color", // 16B(ZenManaged.Color)
    _ => null,
};

List<JsonElement> components = new();
SortedSet<string> usedEnums = new(StringComparer.Ordinal);
HashSet<string> parents = new(StringComparer.Ordinal); // 生成対象のうち、子を持つもの(sealed 判定)
foreach ((string name, JsonElement type) in typesByName.OrderBy(p => p.Key, StringComparer.Ordinal))
{
    if (!IsGeneratedComponent(name))
    {
        continue;
    }
    components.Add(type);
    parents.Add(ResolveParent(type));
    foreach (JsonElement field in DeclaredFields(type))
    {
        if (field.GetProperty("kind").GetString() == "Enum")
        {
            usedEnums.Add(field.GetProperty("type").GetString()!);
        }
    }
}

StringBuilder sb = new();
sb.AppendLine("// <auto-generated>");
sb.AppendLine("// ZenComponentGen が schema.json(C++ リフレクション)から生成。手編集しない。");
sb.AppendLine("// 再生成: Sources/Managed/generate-components.ps1(C++ のコンポーネント/フィールド追加後)。");
sb.AppendLine("// </auto-generated>");
sb.AppendLine("#nullable enable");
sb.AppendLine();
sb.AppendLine("namespace ZenManaged;");

foreach (string enumName in usedEnums)
{
    JsonElement enumType = typesByName[enumName];
    string underlying = EnumUnderlyingCs(enumType.GetProperty("underlying").GetString()!) ?? "int";
    sb.AppendLine();
    sb.AppendLine($"/// <summary>C++ enum {enumName} のミラー(値一致)。</summary>");
    sb.AppendLine($"public enum {enumName} : {underlying}");
    sb.AppendLine("{");
    foreach (JsonElement value in enumType.GetProperty("values").EnumerateArray())
    {
        sb.AppendLine($"    {value.GetProperty("name").GetString()} = {value.GetProperty("value").GetRawText()},");
    }
    sb.AppendLine("}");
}

foreach (JsonElement component in components)
{
    string name = component.GetProperty("name").GetString()!;
    uint typeId = component.GetProperty("id").GetUInt32();
    string parent = ResolveParent(component);
    bool parentIsGenerated = parent != "Component";
    bool hasChildren = parents.Contains(name);
    string sealedModifier = hasChildren ? "" : "sealed ";
    string newModifier = parentIsGenerated ? "new " : ""; // 親 class の static TypeId/TypeName を隠す

    sb.AppendLine();
    sb.AppendLine($"/// <summary>C++ {name} のラッパー(Entity.GetComponent&lt;{name}&gt;())。C++ の継承をそのまま写す。</summary>");
    sb.AppendLine("[GeneratedNativeComponent]");
    sb.AppendLine($"public {sealedModifier}class {name} : {parent}");
    sb.AppendLine("{");
    sb.AppendLine($"    public {newModifier}static uint TypeId => {typeId}u;");
    sb.AppendLine($"    public {newModifier}static string TypeName => \"{name}\";");
    sb.AppendLine();
    sb.AppendLine("    /// <summary>このエンティティのコンポーネントを指すラッパーを作る(存在チェックは IsValid)。</summary>");
    sb.AppendLine($"    public {name}(Entity entity) : this(entity, TypeId) {{ }}");
    sb.AppendLine();
    string ctorAccess = hasChildren ? "private protected" : "private"; // sealed に protected は出せない(CS0628)
    if (parentIsGenerated)
    {
        sb.AppendLine("    // 派生 class から実型 TypeId を受け取る(GetComponent<派生>() のラッパーが派生の TypeId で読むため)。");
        sb.AppendLine($"    {ctorAccess} {name}(Entity entity, uint typeId) : base(entity, typeId) {{ }}");
    }
    else
    {
        sb.AppendLine("    // 派生 class から実型 TypeId を受け取る(統一基底 Component の NativeTypeId に固定)。");
        sb.AppendLine($"    {ctorAccess} {name}(Entity entity, uint typeId)");
        sb.AppendLine("    {");
        sb.AppendLine("        Entity = entity;");
        sb.AppendLine("        NativeTypeId = typeId;");
        sb.AppendLine("    }");
    }

    foreach (JsonElement field in DeclaredFields(component))
    {
        string fieldName = field.GetProperty("name").GetString()!;
        string kind = field.GetProperty("kind").GetString()!;
        bool transient = field.TryGetProperty("flags", out JsonElement flags)
            && flags.EnumerateArray().Any(f => f.GetString() == "Transient");
        if (transient)
        {
            continue; // 実行時キャッシュ(シリアライズ外)は公開しない
        }
        string property = PropertyName(fieldName);
        uint fieldId = Fnv1a32(fieldName);

        string? valueType = kind switch
        {
            "Bool" => "bool",
            "Enum" => field.GetProperty("type").GetString(),
            "Struct" => StructCs(field.GetProperty("type").GetString()!),
            "ResourceRef" => "ResourceRef",
            _ => PrimitiveCs(kind),
        };
        if (valueType is null)
        {
            sb.AppendLine();
            sb.AppendLine($"    // {fieldName}({kind})は未対応のため非公開(String/配列/未知 struct)。");
            continue;
        }

        sb.AppendLine();
        sb.AppendLine($"    /// <summary>{fieldName}(fieldId=0x{fieldId:X8})。不在/型不一致は get=既定値・set=無視。</summary>");
        sb.AppendLine($"    public {valueType} {property}");
        sb.AppendLine("    {");
        // 実型 TypeId(NativeTypeId)で読む——基底 class のアクセサでも、ラッパーが派生として作られていれば
        // 派生の TypeId が使われる(native 解決はどちらでも多相一致)。
        switch (kind)
        {
            case "Bool":
                sb.AppendLine($"        get {{ Native.GetField(Entity.Id, NativeTypeId, {fieldId}u, out byte v); return v != 0; }}");
                sb.AppendLine($"        set {{ byte b = value ? (byte)1 : (byte)0; Native.SetField(Entity.Id, NativeTypeId, {fieldId}u, in b); }}");
                break;
            case "ResourceRef":
                sb.AppendLine($"        get {{ Native.GetResourceRef(Entity.Id, NativeTypeId, {fieldId}u, out ResourceRef v); return v; }}");
                sb.AppendLine($"        set => Native.SetResourceRef(Entity.Id, NativeTypeId, {fieldId}u, in value);");
                break;
            default:
                sb.AppendLine($"        get {{ Native.GetField(Entity.Id, NativeTypeId, {fieldId}u, out {valueType} v); return v; }}");
                sb.AppendLine($"        set => Native.SetField(Entity.Id, NativeTypeId, {fieldId}u, in value);");
                break;
        }
        sb.AppendLine("    }");
    }
    sb.AppendLine("}");
}

// backend 分岐(native/managed)の登録簿。ScriptHost.Boot が RegisterAll を 1 回呼ぶ。
sb.AppendLine();
sb.AppendLine("/// <summary>生成ラッパーの登録(NativeComponentRegistry へ。ScriptHost.Boot から 1 回)。</summary>");
sb.AppendLine("internal static class NativeComponentBootstrap");
sb.AppendLine("{");
sb.AppendLine("    internal static void RegisterAll()");
sb.AppendLine("    {");
foreach (JsonElement component in components)
{
    string name = component.GetProperty("name").GetString()!;
    sb.AppendLine($"        NativeComponentRegistry.Register(typeof({name}), {name}.TypeId, {name}.TypeName, static e => new {name}(e));");
}
sb.AppendLine("    }");
sb.AppendLine("}");

Directory.CreateDirectory(Path.GetDirectoryName(Path.GetFullPath(outPath))!);
File.WriteAllText(outPath, sb.ToString(), new UTF8Encoding(encoderShouldEmitUTF8Identifier: false));
Console.WriteLine($"generated: {outPath} ({components.Count} components, {usedEnums.Count} enums)");
return 0;
