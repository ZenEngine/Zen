using System.Numerics;
using System.Reflection;
using System.Text.Json;

namespace ZenManaged;

/// <summary>
/// スクリプト型の schema JSON エミッタ(エディタ統合用)。C++ の SchemaDump コマンドレットと
/// **同一の JSON v1 形式**で書く: エディタの ReflectionSchemaLoader がそのまま読めて、スクリプト型が
/// `EntityComponent` 派生の ZnClass としてマージされる=Add Component 一覧と詳細パネルに自動で出る。
///
/// 対応メンバ型:
///  - スカラー: bool/int/long/float/double/string
///  - エンジン struct 参照: Vector3(→Vector3f)/Quaternion(→Quaternion)/Color(→LinearColor)。
///    C++ schema 側の既存 ZnStruct を名前参照する=エディタの既存 struct エディタで描画される
///  - enum: C# enum(schema へ category:"enum" として同時出力)
///  - ResourceId&lt;T&gt;(T=リソース型マーカー): kind ResourceRef+resourceTypeId=エディタのアセットピッカー
///  - List&lt;T&gt; / T[]: kind Vector(+element)
///  - ユーザー struct(public フィールドを持つ値型): record として同時出力(再帰)
/// default は既定構築インスタンスから読む(C# の初期化子がエディタの初期値になる)。
///
/// **フォールバック専用**: 正規経路は source generator が record を静的コードで書く
/// (<see cref="ComponentDescriptor.WriteSchemaRecord"/>)。ここは ReflectionScriptSupport が
/// generator 未適用アセンブリを包むときにだけ使う。ファイル出力の枠組みは <see cref="SchemaWriter"/>。
/// </summary>
internal static class SchemaExport
{
    // ===== 型の走査 =====

    internal static void CollectReferencedTypes(Type type, SortedDictionary<string, Type> into)
    {
        foreach ((_, Type memberType, _, _) in EnumerateMembers(type))
        {
            CollectFromMemberType(memberType, into);
        }
    }

    private static void CollectFromMemberType(Type type, SortedDictionary<string, Type> into)
    {
        Type effective = ElementTypeOf(type) ?? type;
        if (effective.IsEnum || IsUserStruct(effective))
        {
            if (effective.FullName != null && into.TryAdd(effective.FullName, effective) && IsUserStruct(effective))
            {
                CollectReferencedTypes(effective, into); // ネスト struct を再帰収集
            }
        }
    }

    /// <summary>
    /// schema に出す public メンバ(フィールド+読み書き可能プロパティ)を列挙する。
    /// スクリプト(Component 派生)は <see cref="ZnPropertyAttribute"/> の付いたメンバだけ(strict opt-in・
    /// C++ の ZNPROPERTY 同等)。ユーザー struct は従来どおり全 public(属性不要)。
    /// </summary>
    /** [EditCondition] / [InlineEditConditionToggle](ZnProperty とは独立の属性)。C++ SchemaDump の "editCondition" / flags と同じ露出。 */
    private static void WriteEditCondition(Utf8JsonWriter writer, MemberInfo member)
    {
        if (member.GetCustomAttribute<InlineEditConditionToggleAttribute>() != null)
        {
            writer.WriteStartArray("flags");
            writer.WriteStringValue("InlineEditConditionToggle");
            writer.WriteEndArray();
        }
        if (member.GetCustomAttribute<EditConditionAttribute>() is { } condition)
        {
            writer.WriteString("editCondition", condition.ConditionMember);
        }
    }

    private static IEnumerable<(string Name, Type Type, object? Default, MemberInfo Member)> EnumerateMembers(Type type)
    {
        bool requireAttribute = typeof(Component).IsAssignableFrom(type);
        object? defaults = null;
        try { defaults = Activator.CreateInstance(type); } catch { /* 既定値なしで出力 */ }

        foreach (FieldInfo field in type.GetFields(BindingFlags.Public | BindingFlags.Instance))
        {
            if (field.DeclaringType == typeof(Component))
            {
                continue;
            }
            if (requireAttribute && field.GetCustomAttribute<ZnPropertyAttribute>() == null)
            {
                continue;
            }
            yield return (field.Name, field.FieldType, defaults != null ? field.GetValue(defaults) : null, field);
        }
        foreach (PropertyInfo property in type.GetProperties(BindingFlags.Public | BindingFlags.Instance))
        {
            if (property.DeclaringType == typeof(Component)
                || property.GetMethod is not { IsPublic: true } || property.SetMethod is not { IsPublic: true })
            {
                continue;
            }
            if (requireAttribute && property.GetCustomAttribute<ZnPropertyAttribute>() == null)
            {
                continue;
            }
            yield return (property.Name, property.PropertyType, defaults != null ? property.GetValue(defaults) : null, property);
        }
    }

    // ===== record / enum の出力 =====

    internal static void WriteRecord(Utf8JsonWriter writer, Type type, string? superName)
    {
        writer.WriteStartObject();
        writer.WriteString("name", type.FullName);
        writer.WriteNumber("id", Fnv1a32(type.FullName!));
        writer.WriteString("category", "record");
        if (superName != null)
        {
            writer.WriteString("super", superName);
        }
        writer.WriteBoolean("constructible", true);
        if (type.GetCustomAttribute<AddComponentMenuAttribute>() is { } menu)
        {
            writer.WriteString("addComponentMenu", menu.MenuPath); // [AddComponentMenu]: 追加メニューに出す(opt-in)
        }
        WriteRequires(writer, type);
        writer.WriteStartArray("fields");
        foreach ((string name, Type memberType, object? defaultValue, MemberInfo member) in EnumerateMembers(type))
        {
            WriteField(writer, type, name, memberType, defaultValue, member);
        }
        writer.WriteEndArray();
        writer.WriteEndObject();
    }

    /// <summary>
    /// [RequireComponent&lt;T&gt;] の schema "requires" 出力(生成コード版と同一意味論: 基底チェーン集約・
    /// native ラッパーは C++ 型名/managed は FullName)。C++ SchemaDump の "requires" と同じ露出。
    /// </summary>
    private static void WriteRequires(Utf8JsonWriter writer, Type type)
    {
        List<string>? names = null;
        var seen = new HashSet<Type>();
        for (Type? current = type; current != null && current != typeof(Component); current = current.BaseType)
        {
            foreach (System.Reflection.CustomAttributeData attribute in current.GetCustomAttributesData())
            {
                Type attributeType = attribute.AttributeType;
                if (!attributeType.IsGenericType
                    || attributeType.GetGenericTypeDefinition() != typeof(RequireComponentAttribute<>))
                {
                    continue;
                }
                Type target = attributeType.GetGenericArguments()[0];
                if (!seen.Add(target))
                {
                    continue;
                }
                bool isNativeWrapper = target.GetCustomAttributes(typeof(GeneratedNativeComponentAttribute), false).Length > 0;
                (names ??= new List<string>()).Add(isNativeWrapper ? target.Name : target.FullName!);
            }
        }
        if (names == null)
        {
            return;
        }
        writer.WriteStartArray("requires");
        foreach (string name in names)
        {
            writer.WriteStringValue(name);
        }
        writer.WriteEndArray();
    }

    internal static void WriteEnum(Utf8JsonWriter writer, Type type)
    {
        writer.WriteStartObject();
        writer.WriteString("name", type.FullName);
        writer.WriteNumber("id", Fnv1a32(type.FullName!));
        writer.WriteString("category", "enum");
        writer.WriteString("underlying", "Int32");
        writer.WriteStartArray("values");
        foreach (object value in Enum.GetValues(type))
        {
            writer.WriteStartObject();
            writer.WriteString("name", value.ToString());
            writer.WriteNumber("value", Convert.ToInt64(value));
            writer.WriteEndObject();
        }
        writer.WriteEndArray();
        writer.WriteEndObject();
    }

    // ===== フィールドの出力 =====

    private static void WriteField(Utf8JsonWriter writer, Type owner, string name, Type memberType, object? defaultValue, MemberInfo member)
    {
        Type? elementType = ElementTypeOf(memberType);
        if (elementType != null)
        {
            // 配列/List: kind Vector + element 記述(default は出さない=C++ SchemaDump と同じ)。
            if (DescribeType(owner, name, elementType) is not { } element)
            {
                return; // 要素が未対応型なら出さない
            }
            writer.WriteStartObject();
            writer.WriteString("name", name);
            writer.WriteString("kind", "Vector");
            writer.WriteStartObject("element");
            WriteTypeDesc(writer, element);
            writer.WriteEndObject();
            WriteEditCondition(writer, member);
            writer.WriteEndObject();
            return;
        }

        if (DescribeType(owner, name, memberType) is not { } desc)
        {
            return; // 未対応型はエディタに出さない(ZTBS 適用側とも対応が取れる)
        }
        writer.WriteStartObject();
        writer.WriteString("name", name);
        WriteTypeDesc(writer, desc);
        WriteDefault(writer, desc, memberType, defaultValue);
        WriteEditCondition(writer, member);
        writer.WriteEndObject();
    }

    /// <summary>型記述(kind + 参照型名/resourceTypeId)。フィールド自身と配列要素の両方がここを通る。</summary>
    private readonly record struct TypeDesc(string Kind, string? TypeName, uint ResourceTypeId);

    private static TypeDesc? DescribeType(Type owner, string memberName, Type type)
    {
        if (type == typeof(bool)) { return new TypeDesc("Bool", null, 0); }
        if (type == typeof(int)) { return new TypeDesc("Int32", null, 0); }
        if (type == typeof(long)) { return new TypeDesc("Int64", null, 0); }
        if (type == typeof(float)) { return new TypeDesc("Float", null, 0); }
        if (type == typeof(double)) { return new TypeDesc("Double", null, 0); }
        if (type == typeof(string)) { return new TypeDesc("String", null, 0); }
        // エンジン struct への名前参照(C++ schema 側の既存 ZnStruct を使う=エディタの既存エディタで描画)。
        if (type == typeof(Vector3)) { return new TypeDesc("Struct", "Vector3f", 0); }
        if (type == typeof(Quaternion)) { return new TypeDesc("Struct", "Quaternion", 0); }
        if (type == typeof(Color)) { return new TypeDesc("Struct", "LinearColor", 0); }
        // 型なし ResourceRef はオーサリング非露出(低レベル専用)。型付き ResourceId<T> は T.Kind が型制約。
        if (type == typeof(ResourceRef)) { return null; }
        if (type.IsGenericType && type.GetGenericTypeDefinition() == typeof(ResourceId<>))
        {
            Type marker = type.GetGenericArguments()[0];
            var kind = (ResourceKind)marker.GetProperty(
                nameof(IResourceType.Kind), BindingFlags.Public | BindingFlags.Static)!.GetValue(null)!;
            return new TypeDesc("ResourceRef", null, (uint)kind);
        }
        // オブジェクト参照: Entity = EntityRef / コンポーネント型 = ComponentRef(型制約 = native は C++ の型名、スクリプトは完全名)。
        if (type == typeof(Entity)) { return new TypeDesc("EntityRef", null, 0); }
        if (IsComponentReferenceType(type)) { return new TypeDesc("ComponentRef", ComponentSchemaName(type), 0); }
        if (type.IsEnum) { return new TypeDesc("Enum", type.FullName, 0); }
        if (IsUserStruct(type)) { return new TypeDesc("Struct", type.FullName, 0); }
        return null;
    }

    private static void WriteTypeDesc(Utf8JsonWriter writer, in TypeDesc desc)
    {
        writer.WriteString("kind", desc.Kind);
        if (desc.TypeName != null)
        {
            // ComponentRef の型制約は C++ SchemaDump と同じ "componentType"(Struct/Enum の "type" とは別の属性)。
            writer.WriteString(desc.Kind == "ComponentRef" ? "componentType" : "type", desc.TypeName);
        }
        if (desc.ResourceTypeId != 0)
        {
            writer.WriteNumber("resourceTypeId", desc.ResourceTypeId);
        }
    }

    private static void WriteDefault(Utf8JsonWriter writer, in TypeDesc desc, Type memberType, object? defaultValue)
    {
        switch (defaultValue)
        {
            case bool b: writer.WriteBoolean("default", b); break;
            case int i: writer.WriteNumber("default", i); break;
            case long l: writer.WriteNumber("default", l); break;
            case float f: writer.WriteNumber("default", f); break;
            case double d: writer.WriteNumber("default", d); break;
            case Vector3 v:
                writer.WriteStartObject("default");
                writer.WriteNumber("_x", v.X); writer.WriteNumber("_y", v.Y); writer.WriteNumber("_z", v.Z);
                writer.WriteEndObject();
                break;
            case Quaternion q:
                writer.WriteStartObject("default");
                writer.WriteNumber("_x", q.X); writer.WriteNumber("_y", q.Y);
                writer.WriteNumber("_z", q.Z); writer.WriteNumber("_w", q.W);
                writer.WriteEndObject();
                break;
            case Color c:
                writer.WriteStartObject("default");
                writer.WriteNumber("_r", c.R); writer.WriteNumber("_g", c.G);
                writer.WriteNumber("_b", c.B); writer.WriteNumber("_a", c.A);
                writer.WriteEndObject();
                break;
            case Enum e: writer.WriteNumber("default", Convert.ToInt64(e)); break;
            default:
                if (desc.Kind == "Struct" && defaultValue != null && IsUserStruct(memberType))
                {
                    // ユーザー struct の既定はサブフィールドのオブジェクトで出す(C++ SchemaDump と同形)。
                    writer.WriteStartObject("default");
                    foreach (FieldInfo field in memberType.GetFields(BindingFlags.Public | BindingFlags.Instance))
                    {
                        switch (field.GetValue(defaultValue))
                        {
                            case bool b: writer.WriteBoolean(field.Name, b); break;
                            case int i: writer.WriteNumber(field.Name, i); break;
                            case long l: writer.WriteNumber(field.Name, l); break;
                            case float f: writer.WriteNumber(field.Name, f); break;
                            case double d: writer.WriteNumber(field.Name, d); break;
                        }
                    }
                    writer.WriteEndObject();
                }
                // string/ResourceRef/List は default を出さない(空/None が正。C++ SchemaDump と同じ)。
                break;
        }
    }

    // ===== ヘルパ =====

    /// <summary>コンポーネント参照として扱うフィールド型か(<see cref="Component"/> の具象派生。基底そのものは型で引けないので対象外)。</summary>
    internal static bool IsComponentReferenceType(Type type)
        => type.IsClass && type != typeof(Component) && typeof(Component).IsAssignableFrom(type);

    /// <summary>schema 上のコンポーネント型名(native の生成ラッパー = C++ の型名 = クラス名 / スクリプト = 完全名)。</summary>
    internal static string ComponentSchemaName(Type type)
        => type.IsDefined(typeof(GeneratedNativeComponentAttribute), inherit: false) ? type.Name : type.FullName!;

    /// <summary>型を値で受ける <see cref="Entity.GetComponent{T}"/>(reflection フォールバック専用)。</summary>
    internal static Component? GetComponentByType(Entity entity, Type type, ulong serial = 0)
    {
        // 個体(serial)が届いていればその個体、無ければその型の最初の 1 個(TaggedConvert.Resolve と同じ意味論)。
        foreach (System.Reflection.MethodInfo method in typeof(Entity).GetMethods())
        {
            if (method.Name == nameof(Entity.GetComponent) && method.IsGenericMethodDefinition
                && method.GetParameters().Length == (serial != 0 ? 1 : 0))
            {
                return (Component?)method.MakeGenericMethod(type).Invoke(entity, serial != 0 ? [serial] : null);
            }
        }
        return null;
    }

    /// <summary>List&lt;T&gt; / T[] の要素型(どちらでもなければ null)。ApplyFields の変換とも共有。</summary>
    internal static Type? ElementTypeOf(Type type)
    {
        if (type.IsArray)
        {
            return type.GetElementType();
        }
        if (type.IsGenericType && type.GetGenericTypeDefinition() == typeof(List<>))
        {
            return type.GetGenericArguments()[0];
        }
        return null;
    }

    /// <summary>スクリプト作者定義の値型(組み込み/エンジン参照型/アセット参照型を除く、struct)。</summary>
    internal static bool IsUserStruct(Type type)
        => type.IsValueType && !type.IsEnum && !type.IsPrimitive
            && type != typeof(Vector3) && type != typeof(Quaternion) && type != typeof(Color) && type != typeof(ResourceRef)
            && type != typeof(Entity) // Entity は参照(EntityRef)であってユーザー struct ではない
            && !(type.IsGenericType && type.GetGenericTypeDefinition() == typeof(ResourceId<>))
            && !typeof(IResourceType).IsAssignableFrom(type)
            && type.Namespace?.StartsWith("System", StringComparison.Ordinal) != true;

    private static uint Fnv1a32(string text)
    {
        uint hash = 2166136261u;
        foreach (char c in text)
        {
            hash = (hash ^ c) * 16777619u;
        }
        return hash;
    }
}
