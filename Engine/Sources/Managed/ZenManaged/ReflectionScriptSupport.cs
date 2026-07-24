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
        WriteSchemaRecord = writer => SchemaExport.WriteRecord(writer, type, superName: "EntityComponent"),
        SchemaReferencedTypes = CollectReferenced(type),
        Updates = CollectUpdates(type),
        RequiredComponents = CollectRequiredComponents(type),
    };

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
        return result;
    }

    // ===== プロパティ適用(ZTBS bag → public フィールド/プロパティ) =====

    private static void ApplyBag(Component instance, Dictionary<string, object?> bag)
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
                        && Convert(value, field.FieldType) is { } converted)
                    {
                        field.SetValue(instance, converted);
                    }
                    continue;
                }
                PropertyInfo? property = type.GetProperty(name, BindingFlags.Public | BindingFlags.Instance);
                if (property?.SetMethod is { IsPublic: true }
                    && property.GetCustomAttribute<ZnPropertyAttribute>() != null
                    && Convert(value, property.PropertyType) is { } convertedProperty)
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

    /// <summary>
    /// ZTBS の値 → メンバ型へ変換(不一致/未対応は null=既定のまま)。SchemaExport が出す型面と 1:1:
    /// スカラー/Vector3・Quaternion・Color(エンジン struct のフィールド名 _x.. で往復)/enum/ResourceRef({low,high})/
    /// List・配列(位置保持=変換不能要素は既定値で埋める)/ユーザー struct(再帰)。
    /// </summary>
    private static object? Convert(object value, Type target)
    {
        if (target == typeof(float)) { return TaggedConvert.TryGetFloat(value, out float f) ? f : null; }
        if (target == typeof(double)) { return TaggedConvert.TryGetDouble(value, out double d) ? d : null; }
        if (target == typeof(int)) { return TaggedConvert.TryGetInt(value, out int i) ? i : null; }
        if (target == typeof(long)) { return TaggedConvert.TryGetLong(value, out long l) ? l : null; }
        if (target == typeof(bool)) { return TaggedConvert.TryGetBool(value, out bool b) ? b : null; }
        if (target == typeof(string)) { return value as string; }
        if (target.IsEnum) { return value is long enumValue ? Enum.ToObject(target, enumValue) : null; }
        if (target == typeof(Vector3)) { return TaggedConvert.TryGetVector3(value, out Vector3 v) ? v : null; }
        if (target == typeof(Quaternion)) { return TaggedConvert.TryGetQuaternion(value, out Quaternion q) ? q : null; }
        if (target == typeof(Color)) { return TaggedConvert.TryGetColor(value, out Color c) ? c : null; }
        if (target == typeof(ResourceRef)) { return TaggedConvert.TryGetResourceRef(value, out ResourceRef a) ? a : null; }
        if (target.IsGenericType && target.GetGenericTypeDefinition() == typeof(SoftResourceRef<>))
        {
            // 型付き SoftResourceRef<T>: wire は {low,high} で型なし版と同一。public ctor で構築する。
            return TaggedConvert.TryGetResourceRef(value, out ResourceRef typed)
                ? Activator.CreateInstance(target, typed.Low, typed.High)
                : null;
        }
        if (SchemaExport.ElementTypeOf(target) is { } elementType)
        {
            if (value is not List<object?> items)
            {
                return null;
            }
            if (target.IsArray)
            {
                var array = Array.CreateInstance(elementType, items.Count);
                for (int i = 0; i < items.Count; i++)
                {
                    array.SetValue(ConvertElement(items[i], elementType), i);
                }
                return array;
            }
            var list = (IList)Activator.CreateInstance(target)!;
            foreach (object? item in items)
            {
                list.Add(ConvertElement(item, elementType)); // 位置が意味を持つ=変換不能でも既定値で場所を埋める
            }
            return list;
        }
        if (SchemaExport.IsUserStruct(target) && value is Dictionary<string, object?> structBag)
        {
            object boxed = Activator.CreateInstance(target)!;
            foreach (FieldInfo field in target.GetFields(BindingFlags.Public | BindingFlags.Instance))
            {
                if (structBag.TryGetValue(field.Name, out object? fieldValue) && fieldValue != null
                    && Convert(fieldValue, field.FieldType) is { } converted)
                {
                    field.SetValue(boxed, converted);
                }
            }
            return boxed;
        }
        return null;
    }

    private static object? ConvertElement(object? value, Type elementType)
        => (value != null ? Convert(value, elementType) : null)
            ?? (elementType.IsValueType ? Activator.CreateInstance(elementType)
                : elementType == typeof(string) ? string.Empty : null);
}
