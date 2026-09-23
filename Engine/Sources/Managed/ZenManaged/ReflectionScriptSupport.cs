using System.Collections;
using System.Numerics;
using System.Reflection;
using System.Text.Json;

namespace ZenManaged;

/// <summary>
/// reflection ベースのスクリプト型サポート(**フォールバック専用**)。正規経路は source generator
/// (ZenManaged.SourceGen)が焼く静的コードで、ここは generator 未適用のゲームアセンブリを
/// 同じ <see cref="ComponentDescriptor"/> の形へ包むための互換層。NativeAOT/トリミングでは動かない。
/// 変換意味論(Convert)は生成コードの正であり、両者は 1:1 を保つこと。
/// </summary>
internal static class ReflectionScriptSupport
{
    public static ComponentDescriptor CreateDescriptor(Type type) => new()
    {
        TypeName = type.FullName!,
        Create = () => (Component)Activator.CreateInstance(type)!,
        Apply = (instance, bag) => ApplyBag(instance, bag),
        Rebind = RebindBag,
        CollectHardRefs = ContainsHardRefs(type, new HashSet<Type>()) ? CollectHardRefsOf : null,
        WriteSchemaRecord = writer => SchemaExport.WriteRecord(writer, type, SchemaExport.SuperNameOf(type)),
        SchemaReferencedTypes = CollectReferenced(type),
        Updates = CollectUpdates(type),
        RequiredComponents = CollectRequiredComponents(type),
        FormerNames = FormerNamesOf(type),
    };

    internal static IReadOnlyList<string> FormerNamesOf(Type type)
        => type.GetCustomAttributes<FormerNameAttribute>(inherit: false).Select(static a => a.Name).ToArray();

    /// <summary>
    /// [RequireComponent&lt;T&gt;] の収集(生成コード版と同じ意味論: 基底チェーンを集約・重複は 1 つ)。
    /// generic attribute は AttributeType の型引数から T を取り出す。
    /// </summary>
    private static IReadOnlyList<Type> CollectRequiredComponents(Type type)
    {
        var required = new List<Type>();
        var seen = new HashSet<Type>();
        for (Type? current = type; current != null && current != typeof(Component); current = current.BaseType)
        {
            foreach (CustomAttributeData attribute in current.GetCustomAttributesData())
            {
                Type attributeType = attribute.AttributeType;
                if (attributeType.IsGenericType
                    && attributeType.GetGenericTypeDefinition() == typeof(RequireComponentAttribute<>))
                {
                    Type argument = attributeType.GetGenericArguments()[0];
                    if (seen.Add(argument))
                    {
                        required.Add(argument);
                    }
                }
            }
        }
        return required;
    }

    /// <summary>
    /// [Update] メソッドの収集(生成コード版と同じ制約: void・引数は in TickContext 1 個・位相ごとに 1 つ)。
    /// 呼び出しは MethodInfo.Invoke(boxing あり)= フォールバック限定の性能で妥協する。
    /// </summary>
    private static IReadOnlyList<ComponentUpdate> CollectUpdates(Type type)
    {
        var updates = new List<ComponentUpdate>();
        var seenPhases = new HashSet<UpdatePhase>();
        foreach (MethodInfo method in type.GetMethods(
            BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance))
        {
            if (method.GetCustomAttribute<UpdateAttribute>() is not { } attribute)
            {
                continue;
            }
            ParameterInfo[] parameters = method.GetParameters();
            if (method.ReturnType != typeof(void) || parameters.Length != 1
                || parameters[0].ParameterType.GetElementType() != typeof(TickContext)
                    && parameters[0].ParameterType != typeof(TickContext))
            {
                Native.LogWarning(
                    $"[Update] のシグネチャが不正です({type.Name}.{method.Name})。void メソッド名(in TickContext) にしてください");
                continue;
            }
            if (!seenPhases.Add(attribute.Phase))
            {
                Native.LogWarning($"[Update] の位相 {attribute.Phase} が重複しています({type.Name}.{method.Name}。無視)");
                continue;
            }
            MethodInfo captured = method;
            updates.Add(new ComponentUpdate
            {
                Phase = attribute.Phase,
                Invoke = (component, context) => captured.Invoke(component, [context]),
            });
        }
        return updates;
    }

    /// <summary>
    /// 型参照の候補階層([SubclassRoot] の根と派生)の登録(生成コード版 CreateTypeEntries と同じ: 生成・schema 付き)。
    /// 根は super を持たない class record、派生は実際の基底を super にする。
    /// </summary>
    internal static ScriptTypeEntry CreateHierarchyEntry(Type type, Type root)
    {
        bool constructible = !type.IsAbstract && type.GetConstructor(Type.EmptyTypes) is { IsPublic: true };
        string? superName = type == root ? null : type.BaseType!.FullName;
        var referenced = new SortedDictionary<string, Type>(StringComparer.Ordinal);
        SchemaExport.CollectReferencedTypes(type, referenced);
        var referencedWriters = new List<KeyValuePair<string, Action<Utf8JsonWriter>>>(referenced.Count);
        foreach ((string name, Type referencedType) in referenced)
        {
            Action<Utf8JsonWriter> write = referencedType.IsEnum
                ? writer => SchemaExport.WriteEnum(writer, referencedType)
                : writer => SchemaExport.WriteRecord(writer, referencedType, superName: null);
            referencedWriters.Add(new KeyValuePair<string, Action<Utf8JsonWriter>>(name, write));
        }
        return new ScriptTypeEntry
        {
            TypeName = type.FullName!,
            Type = type,
            Create = constructible ? () => Activator.CreateInstance(type)! : null,
            Apply = constructible ? ApplyBag : null,
            WriteSchemaRecord = writer => SchemaExport.WriteRecord(writer, type, superName, constructible, isClass: true),
            SchemaReferencedTypes = referencedWriters,
            FormerNames = FormerNamesOf(type),
        };
    }

    /// <summary>型参照の候補階層の根(自分から基底へたどって最初に [SubclassRoot] を宣言している型。無ければ null)。</summary>
    internal static Type? FindSubclassRoot(Type type)
    {
        for (Type? current = type; current != null; current = current.BaseType)
        {
            if (current.GetCustomAttribute<SubclassRootAttribute>(inherit: false) != null)
            {
                return current;
            }
        }
        return null;
    }

    private static IReadOnlyList<KeyValuePair<string, Action<Utf8JsonWriter>>> CollectReferenced(Type type)
    {
        var referenced = new SortedDictionary<string, Type>(StringComparer.Ordinal);
        SchemaExport.CollectReferencedTypes(type, referenced);
        var result = new List<KeyValuePair<string, Action<Utf8JsonWriter>>>(referenced.Count);
        foreach ((string name, Type referencedType) in referenced)
        {
            Action<Utf8JsonWriter> write = referencedType.IsEnum
                ? writer => SchemaExport.WriteEnum(writer, referencedType)
                : writer => SchemaExport.WriteRecord(writer, referencedType, superName: null);
            result.Add(new KeyValuePair<string, Action<Utf8JsonWriter>>(name, write));
        }
        // 中間の基底クラス(生成コード版の CollectBaseRecords と同じ: 作れない record・宣言したフィールドだけ)。
        for (Type? current = type.BaseType; current != null && current != typeof(Component); current = current.BaseType)
        {
            Type baseType = current;
            result.Add(new KeyValuePair<string, Action<Utf8JsonWriter>>(baseType.FullName!,
                writer => SchemaExport.WriteRecord(writer, baseType, SchemaExport.SuperNameOf(baseType), constructible: false)));
        }
        return result;
    }

    // ===== プロパティ適用(ZTBS bag → public フィールド/プロパティ) =====

    internal static void ApplyBag(object instance, Dictionary<string, object?> bag)
    {
        Type type = instance.GetType();
        foreach ((string name, object? value) in bag)
        {
            if (value == null)
            {
                continue;
            }
            try
            {
                // strict opt-in: [ZnProperty] の付いたメンバだけ適用(schema と同じ集合。生成コード版と 1:1)。
                FieldInfo? field = type.GetField(name, BindingFlags.Public | BindingFlags.Instance);
                if (field != null)
                {
                    if (field.GetCustomAttribute<ZnPropertyAttribute>() != null
                        && TryConvert(value, field.FieldType, out object? converted))
                    {
                        field.SetValue(instance, converted);
                    }
                    continue;
                }
                PropertyInfo? property = type.GetProperty(name, BindingFlags.Public | BindingFlags.Instance);
                if (property?.SetMethod is { IsPublic: true }
                    && property.GetCustomAttribute<ZnPropertyAttribute>() != null
                    && TryConvert(value, property.PropertyType, out object? convertedProperty))
                {
                    property.SetValue(instance, convertedProperty);
                }
            }
            catch (Exception e)
            {
                Native.LogWarning($"Script property apply failed ({type.Name}.{name}): {e.Message}");
            }
        }
    }

    // ===== hard 参照の収集(ComponentDescriptor.CollectHardRefs。生成コード版 CollectHardRefs_* と同一意味論) =====

    /// <summary>型(の [ZnProperty] メンバ・構造体の中・配列/List の要素)に hard 参照があるか。</summary>
    private static bool ContainsHardRefs(Type type, HashSet<Type> visiting)
    {
        if (SchemaExport.IsHardResourceType(type)) { return true; }
        if (SchemaExport.ElementTypeOf(type) is { } element) { return ContainsHardRefs(element, visiting); }
        if (type != typeof(Component) && !typeof(Component).IsAssignableFrom(type) && !SchemaExport.IsUserStruct(type)) { return false; }
        if (!visiting.Add(type)) { return false; }
        try
        {
            foreach (FieldInfo field in type.GetFields(BindingFlags.Public | BindingFlags.Instance))
            {
                if (field.GetCustomAttribute<ZnPropertyAttribute>() != null && ContainsHardRefs(field.FieldType, visiting)) { return true; }
            }
            foreach (PropertyInfo property in type.GetProperties(BindingFlags.Public | BindingFlags.Instance))
            {
                if (property.GetCustomAttribute<ZnPropertyAttribute>() != null && ContainsHardRefs(property.PropertyType, visiting)) { return true; }
            }
            return false;
        }
        finally
        {
            visiting.Remove(type);
        }
    }

    private static void CollectHardRefsOf(Component instance, List<ResourceRef> output) => CollectHardRefsValue(instance, output, 0);

    private static void CollectHardRefsValue(object? value, List<ResourceRef> output, int depth)
    {
        if (value == null || depth > 16) { return; }
        Type type = value.GetType();
        if (SchemaExport.IsHardResourceType(type))
        {
            ulong low = (ulong)type.GetProperty("Low")!.GetValue(value)!;
            ulong high = (ulong)type.GetProperty("High")!.GetValue(value)!;
            if (low != 0 || high != 0) { output.Add(new ResourceRef { Low = low, High = high }); }
            return;
        }
        if (value is System.Collections.IList list && SchemaExport.ElementTypeOf(type) != null)
        {
            foreach (object? item in list) { CollectHardRefsValue(item, output, depth + 1); }
            return;
        }
        if (!(value is Component) && !SchemaExport.IsUserStruct(type)) { return; }
        foreach (FieldInfo field in type.GetFields(BindingFlags.Public | BindingFlags.Instance))
        {
            if (field.GetCustomAttribute<ZnPropertyAttribute>() != null) { CollectHardRefsValue(field.GetValue(value), output, depth + 1); }
        }
        foreach (PropertyInfo property in type.GetProperties(BindingFlags.Public | BindingFlags.Instance))
        {
            if (property.GetCustomAttribute<ZnPropertyAttribute>() != null && property.GetMethod is { IsPublic: true })
            {
                CollectHardRefsValue(property.GetValue(value), output, depth + 1);
            }
        }
    }

    // ===== 参照だけの結び直し(ComponentDescriptor.Rebind。生成コード版 Rebind_* と同一意味論) =====

    internal static void RebindBag(Component instance, Dictionary<string, object?> bag, ulong target)
    {
        Type type = instance.GetType();
        foreach ((string name, object? value) in bag)
        {
            if (value == null)
            {
                continue;
            }
            try
            {
                FieldInfo? field = type.GetField(name, BindingFlags.Public | BindingFlags.Instance);
                if (field != null)
                {
                    if (field.GetCustomAttribute<ZnPropertyAttribute>() != null)
                    {
                        object? current = field.GetValue(instance);
                        if (RebindValue(ref current, field.FieldType, value, target))
                        {
                            field.SetValue(instance, current);
                        }
                    }
                    continue;
                }
                PropertyInfo? property = type.GetProperty(name, BindingFlags.Public | BindingFlags.Instance);
                if (property is { GetMethod.IsPublic: true, SetMethod.IsPublic: true }
                    && property.GetCustomAttribute<ZnPropertyAttribute>() != null)
                {
                    object? current = property.GetValue(instance);
                    if (RebindValue(ref current, property.PropertyType, value, target))
                    {
                        property.SetValue(instance, current);
                    }
                }
            }
            catch (Exception e)
            {
                Native.LogWarning($"Script reference rebind failed ({type.Name}.{name}): {e.Message}");
            }
        }
    }

    /// <summary>
    /// 1 つの値の結び直し。戻り値 = <paramref name="current"/> を**差し替えた**か(呼び出し側がメンバへ書き戻す)。
    /// 配列 / List は中身をその場で直すので false のまま。
    /// </summary>
    private static bool RebindValue(ref object? current, Type type, object value, ulong target)
    {
        if (SchemaExport.IsComponentReferenceType(type))
        {
            if (current is Component { IsValid: true } || value is not TaggedObjectRef reference
                || reference.Entity != target || target == 0
                || SchemaExport.GetComponentByType(new Entity(target), type, reference.Component) is not { } resolved)
            {
                return false;
            }
            current = resolved;
            return true;
        }
        if (SchemaExport.ElementTypeOf(type) is { } elementType)
        {
            // 要素数が blob と同じときだけ、同じ位置のスロットを対象にする。
            if (current is not IList slots || value is not List<object?> items || slots.Count != items.Count)
            {
                return false;
            }
            for (int i = 0; i < items.Count; i++)
            {
                object? element = slots[i];
                if (items[i] is { } item && RebindValue(ref element, elementType, item, target))
                {
                    slots[i] = element;
                }
            }
            return false;
        }
        if (SchemaExport.IsUserStruct(type) && value is Dictionary<string, object?> structBag && current != null)
        {
            bool changed = false;
            foreach (FieldInfo field in type.GetFields(BindingFlags.Public | BindingFlags.Instance))
            {
                if (structBag.TryGetValue(field.Name, out object? fieldValue) && fieldValue != null)
                {
                    object? fieldCurrent = field.GetValue(current);
                    if (RebindValue(ref fieldCurrent, field.FieldType, fieldValue, target))
                    {
                        field.SetValue(current, fieldCurrent); // current は箱 = 箱の中身を書き換える
                        changed = true;
                    }
                }
            }
            return changed;
        }
        return false;
    }

    /// <summary>
    /// ZTBS の値 → メンバ型へ変換。SchemaExport が出す型面と 1:1:
    /// スカラー/Vector3・Quaternion・Color(エンジン struct のフィールド名 _x.. で往復)/enum/ResourceRef({low,high})/
    /// Entity・コンポーネント参照/List・配列(位置保持=変換不能要素は既定値で埋める)/ユーザー struct(再帰)。
    ///
    /// <para>
    /// **「変換できたか」(戻り値)と「変換した結果」(<paramref name="result"/>)は別**。参照は結果が <c>null</c> でも成功であり
    /// (相手が居ない / 型が合わない / 未設定 = <c>null</c> を代入して前の値を引きずらない)、戻り値が偽のとき(値の形が
    /// メンバ型と合わない / 未対応の型)だけメンバを既定のまま残す。生成コード版(<c>TaggedConvert.TryGet*</c> の戻り値で
    /// 代入を決める)と同じ意味論。
    /// </para>
    /// </summary>
    private static bool TryConvert(object value, Type target, out object? result)
    {
        result = null;
        if (target == typeof(float)) { bool ok = TaggedConvert.TryGetFloat(value, out float f); result = f; return ok; }
        if (target == typeof(double)) { bool ok = TaggedConvert.TryGetDouble(value, out double d); result = d; return ok; }
        if (target == typeof(int)) { bool ok = TaggedConvert.TryGetInt(value, out int i); result = i; return ok; }
        if (target == typeof(long)) { bool ok = TaggedConvert.TryGetLong(value, out long l); result = l; return ok; }
        if (target == typeof(bool)) { bool ok = TaggedConvert.TryGetBool(value, out bool b); result = b; return ok; }
        if (target == typeof(string)) { result = value as string; return result != null; }
        if (target.IsGenericType && target.GetGenericTypeDefinition() == typeof(ScriptDataRef<>))
        {
            bool ok = TaggedConvert.TryGetResourceRef(value, out ResourceRef asset);
            result = Activator.CreateInstance(target, asset.Low, asset.High); // ScriptData 資産の Guid
            return ok;
        }
        if (target.IsGenericType && target.GetGenericTypeDefinition() == typeof(SubclassOf<>))
        {
            result = Activator.CreateInstance(target, value as string); // 型参照 = 型名の文字列
            return value is string;
        }
        if (target.IsEnum)
        {
            if (value is not long enumValue)
            {
                return false;
            }
            result = Enum.ToObject(target, enumValue);
            return true;
        }
        if (target == typeof(Vector3)) { bool ok = TaggedConvert.TryGetVector3(value, out Vector3 v); result = v; return ok; }
        if (target == typeof(Quaternion)) { bool ok = TaggedConvert.TryGetQuaternion(value, out Quaternion q); result = q; return ok; }
        if (target == typeof(Color)) { bool ok = TaggedConvert.TryGetColor(value, out Color c); result = c; return ok; }
        if (target == typeof(ResourceRef)) { bool ok = TaggedConvert.TryGetResourceRef(value, out ResourceRef a); result = a; return ok; }
        if (target == typeof(Entity)) { bool ok = TaggedConvert.TryGetEntity(value, out Entity e); result = e; return ok; }
        if (SchemaExport.IsComponentReferenceType(target))
        {
            // コンポーネント参照: 届いたハンドルの Entity から型で引く(TaggedConvert.TryGetComponent<T> と同じ意味論)。
            // 参照として届いていれば成功。相手が居ない / 型が合わないときの結果は null(= null を代入する)。
            if (value is not TaggedObjectRef reference)
            {
                return false;
            }
            result = reference.Entity != 0 ? SchemaExport.GetComponentByType(new Entity(reference.Entity), target, reference.Component) : null;
            return true;
        }
        if (SchemaExport.IsHardResourceType(target))
        {
            // hard 参照(無印のアセット型): wire は {low,high}。public ctor (low, high) で構築する。
            if (!TaggedConvert.TryGetResourceRef(value, out ResourceRef hard))
            {
                return false;
            }
            result = Activator.CreateInstance(target, hard.Low, hard.High);
            return true;
        }
        if (target.IsGenericType && target.GetGenericTypeDefinition() == typeof(ResourceId<>))
        {
            // 型付き ResourceId<T>: wire は {low,high} で型なし版と同一。public ctor で構築する。
            if (!TaggedConvert.TryGetResourceRef(value, out ResourceRef typed))
            {
                return false;
            }
            result = Activator.CreateInstance(target, typed.Low, typed.High);
            return true;
        }
        if (SchemaExport.ElementTypeOf(target) is { } elementType)
        {
            if (value is not List<object?> items)
            {
                return false;
            }
            if (target.IsArray)
            {
                var array = Array.CreateInstance(elementType, items.Count);
                for (int i = 0; i < items.Count; i++)
                {
                    array.SetValue(ConvertElement(items[i], elementType), i);
                }
                result = array;
                return true;
            }
            var list = (IList)Activator.CreateInstance(target)!;
            foreach (object? item in items)
            {
                list.Add(ConvertElement(item, elementType)); // 位置が意味を持つ=変換不能でも既定値で場所を埋める
            }
            result = list;
            return true;
        }
        if (SchemaExport.IsUserStruct(target) && value is Dictionary<string, object?> structBag)
        {
            object boxed = Activator.CreateInstance(target)!;
            foreach (FieldInfo field in target.GetFields(BindingFlags.Public | BindingFlags.Instance))
            {
                if (structBag.TryGetValue(field.Name, out object? fieldValue) && fieldValue != null
                    && TryConvert(fieldValue, field.FieldType, out object? converted))
                {
                    field.SetValue(boxed, converted);
                }
            }
            result = boxed;
            return true;
        }
        return false;
    }

    private static object? ConvertElement(object? value, Type elementType)
    {
        if (value != null && TryConvert(value, elementType, out object? converted))
        {
            return converted; // 参照の要素は null も正しい結果(相手が居ない)
        }
        return elementType.IsValueType ? Activator.CreateInstance(elementType)
            : elementType == typeof(string) ? string.Empty : null;
    }
}
