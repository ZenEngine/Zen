using System.Reflection;

namespace ZenManaged;

/// <summary>
/// ホットリロードで GameRules を作り直すときのフィールドの引き継ぎ(Docs/Design/GameFramework.md §5)。
///
/// <para>引き継ぐのは、旧アセンブリを掴まない値だけ: 回収対象でない型の値型(数値・bool・Vector3・Entity など)と文字列。
/// ゲームの型の列挙は数値で控え、新しい型の同名の列挙へ戻す。ゲームの型のオブジェクト・コレクションは控えない(掴むと旧
/// アセンブリをアンロードできない)ので、新しいインスタンスでは既定値のまま(<see cref="GameRules.OnReloaded"/> で作り直す)。</para>
///
/// <para>突き合わせのキーは「宣言した型の正典名 + フィールド名」、値は型の正典名が一致するときだけ戻す(型を変えたフィールドは
/// 既定値)。<see cref="GameRules"/> 自身のフィールド(Session / Experience)は対象外(作り直しの側が設定する)。</para>
/// </summary>
internal static class GameRulesCarryOver
{
    private const BindingFlags InstanceFields =
        BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly;

    /// <summary>控えた 1 値(型の正典名 + 値。列挙は基底の数値)。</summary>
    private sealed record Entry(string TypeName, object? Value);

    public static Dictionary<string, object?> Capture(GameRules rules)
    {
        var captured = new Dictionary<string, object?>(StringComparer.Ordinal);
        foreach (FieldInfo field in FieldsOf(rules.GetType()))
        {
            Type type = field.FieldType;
            object? value = field.GetValue(rules);
            if (type.IsEnum)
            {
                // 列挙は数値で控える(ゲームの型の列挙でも旧アセンブリを掴まない)。
                captured[KeyOf(field)] = new Entry(type.FullName ?? type.Name,
                    value == null ? null : Convert.ChangeType(value, Enum.GetUnderlyingType(type)));
            }
            else if (IsCarryable(type))
            {
                captured[KeyOf(field)] = new Entry(type.FullName ?? type.Name, value);
            }
        }
        return captured;
    }

    public static void Apply(GameRules rules, Dictionary<string, object?> captured)
    {
        foreach (FieldInfo field in FieldsOf(rules.GetType()))
        {
            if (field.IsInitOnly || !captured.TryGetValue(KeyOf(field), out object? boxed) || boxed is not Entry entry)
            {
                continue;
            }
            Type type = field.FieldType;
            if (!string.Equals(type.FullName ?? type.Name, entry.TypeName, StringComparison.Ordinal))
            {
                continue; // 型を変えたフィールドは既定値のまま
            }
            try
            {
                field.SetValue(rules, type.IsEnum && entry.Value != null ? Enum.ToObject(type, entry.Value) : entry.Value);
            }
            catch (Exception e) when (e is ArgumentException or FieldAccessException)
            {
                Native.LogWarning($"GameRules のフィールド {field.Name} を引き継げませんでした: {e.Message}");
            }
        }
    }

    // GameRules の派生で宣言されたフィールド(自動プロパティの裏も含む)。GameRules 自身は含めない。
    private static IEnumerable<FieldInfo> FieldsOf(Type type)
    {
        for (Type? current = type; current != null && current != typeof(GameRules); current = current.BaseType)
        {
            foreach (FieldInfo field in current.GetFields(InstanceFields))
            {
                if (!field.IsLiteral)
                {
                    yield return field;
                }
            }
        }
    }

    private static string KeyOf(FieldInfo field) => $"{field.DeclaringType?.FullName}::{field.Name}";

    // 旧アセンブリを掴まない値か: 文字列、または回収対象でない型(型引数も含めて)の値型。
    private static bool IsCarryable(Type type)
    {
        if (type == typeof(string))
        {
            return true;
        }
        return type.IsValueType && !ReferencesCollectible(type);
    }

    private static bool ReferencesCollectible(Type type)
    {
        if (type.Assembly.IsCollectible)
        {
            return true;
        }
        if (type.IsGenericType)
        {
            foreach (Type argument in type.GetGenericArguments())
            {
                if (ReferencesCollectible(argument))
                {
                    return true;
                }
            }
        }
        return false;
    }
}
