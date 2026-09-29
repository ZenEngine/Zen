using System.Collections.Immutable;
using System.ComponentModel;
using System.Globalization;
using System.Numerics;

namespace ZenManaged.Settings;

/// <summary>設定の項目の説明(コメントの生成・<c>settings.describe</c>)。</summary>
public sealed record SettingsFieldInfo(
    string Name,
    string TypeName,
    string? RangeText,
    string? Description,
    IReadOnlyList<string> FormerNames);

/// <summary>読み込みの報告(寛容な読み込みで丸めた・既定値へ戻した項目)。</summary>
public sealed class SettingsReadContext
{
    private readonly List<string> _warnings = new();

    public SettingsReadContext(string section) => Section = section;

    public string Section { get; }

    public IReadOnlyList<string> Warnings => _warnings;

    public void Warn(string key, string message) => _warnings.Add($"[{Section}] {key}: {message}");
}

/// <summary>
/// 設定の型 1 つの「木 ↔ record」の変換(SourceGen が <see cref="UserSettingsSection"/> の派生ごとに生成する。手で書かない)。
/// </summary>
[EditorBrowsable(EditorBrowsableState.Never)]
public abstract class UserSettingsCodec
{
    public abstract Type SectionType { get; }

    /// <summary>セクションのパス(<c>Display</c> / <c>Game.Accessibility</c>)。</summary>
    public abstract string Section { get; }

    /// <summary>旧いセクションのパス(型の <c>[FormerName]</c> から)。</summary>
    public abstract IReadOnlyList<string> FormerSections { get; }

    /// <summary>エンジンが定義する設定か(ZenManaged の型。デバイスより前に読む)。</summary>
    public abstract bool IsEngine { get; }

    public abstract IReadOnlyList<SettingsFieldInfo> Fields { get; }

    public abstract UserSettingsSection CreateDefault();

    /// <summary>表から読む(無い・不正な項目は既定値。範囲外は丸める。どちらも ctx に報告)。</summary>
    public abstract UserSettingsSection Read(SettingsTable? table, SettingsReadContext context);

    /// <summary>
    /// 表へ書く。既定値と違う項目だけを書き、既定値の項目は取り除く(<paramref name="includeDefaults"/> なら全部書く = 既定値の表示用)。
    /// 旧名のキーは取り除く。表にある知らないキーには触れない。
    /// </summary>
    public abstract void Write(SettingsTable table, UserSettingsSection value, bool includeDefaults);

    /// <summary>コードからの値を厳格に検証する(範囲外・列挙の範囲外・null)。正しければ null、誤りなら理由。</summary>
    public abstract string? Validate(UserSettingsSection value);
}

/// <summary>SourceGen が作るコードから使う読み書きの部品(手で使わない)。</summary>
[EditorBrowsable(EditorBrowsableState.Never)]
public static class SettingsCodecHelpers
{
    // ===== 読み込み(寛容) =====

    private static bool TryFind(SettingsTable? table, string key, string[] formerNames, out object? raw)
    {
        raw = null;
        if (table == null)
        {
            return false;
        }
        if (table.TryGet(key, out raw))
        {
            return true;
        }
        foreach (string former in formerNames)
        {
            if (table.TryGet(former, out raw))
            {
                return true;
            }
        }
        return false;
    }

    public static bool ReadBool(SettingsTable? table, string key, string[] former, bool fallback, SettingsReadContext context)
    {
        if (!TryFind(table, key, former, out object? raw))
        {
            return fallback;
        }
        if (raw is bool b)
        {
            return b;
        }
        context.Warn(key, $"true / false ではありません({SettingsTable.FormatValue(raw)})。既定値を使います");
        return fallback;
    }

    public static long ReadInteger(SettingsTable? table, string key, string[] former, long fallback, long min, long max, SettingsReadContext context)
    {
        if (!TryFind(table, key, former, out object? raw))
        {
            return fallback;
        }
        long value;
        switch (raw)
        {
            case long l:
                value = l;
                break;
            case double d when Math.Abs(d - Math.Round(d)) < 1e-9 && !double.IsInfinity(d):
                value = (long)Math.Round(d);
                break;
            default:
                context.Warn(key, $"整数ではありません({SettingsTable.FormatValue(raw)})。既定値を使います");
                return fallback;
        }
        if (value < min || value > max)
        {
            long clamped = Math.Clamp(value, min, max);
            context.Warn(key, $"範囲 {min}〜{max} の外です({value})。{clamped} に丸めます");
            return clamped;
        }
        return value;
    }

    public static double ReadNumber(SettingsTable? table, string key, string[] former, double fallback, double min, double max, SettingsReadContext context)
    {
        if (!TryFind(table, key, former, out object? raw))
        {
            return fallback;
        }
        double value;
        switch (raw)
        {
            case double d:
                value = d;
                break;
            case long l:
                value = l;
                break;
            default:
                context.Warn(key, $"数ではありません({SettingsTable.FormatValue(raw)})。既定値を使います");
                return fallback;
        }
        if (double.IsNaN(value) || double.IsInfinity(value))
        {
            context.Warn(key, "有限の数ではありません。既定値を使います");
            return fallback;
        }
        if (value < min || value > max)
        {
            double clamped = Math.Clamp(value, min, max);
            context.Warn(key, $"範囲 {Format(min)}〜{Format(max)} の外です({Format(value)})。{Format(clamped)} に丸めます");
            return clamped;
        }
        return value;
    }

    public static string ReadString(SettingsTable? table, string key, string[] former, string fallback, SettingsReadContext context)
    {
        if (!TryFind(table, key, former, out object? raw))
        {
            return fallback;
        }
        if (raw is string s)
        {
            return s;
        }
        context.Warn(key, $"文字列ではありません({SettingsTable.FormatValue(raw)})。既定値を使います");
        return fallback;
    }

    public static TEnum ReadEnum<TEnum>(SettingsTable? table, string key, string[] former, TEnum fallback, SettingsReadContext context)
        where TEnum : struct, Enum
    {
        if (!TryFind(table, key, former, out object? raw))
        {
            return fallback;
        }
        if (raw is string s && Enum.TryParse(s, ignoreCase: false, out TEnum value) && Enum.IsDefined(value) && !IsNumeric(s))
        {
            return value;
        }
        context.Warn(key, $"{string.Join(" / ", Enum.GetNames<TEnum>())} のどれでもありません({SettingsTable.FormatValue(raw)})。既定値を使います");
        return fallback;
    }

    private static bool IsNumeric(string s) => s.Length > 0 && (char.IsDigit(s[0]) || s[0] == '-');

    public static Vector2 ReadVector2(SettingsTable? table, string key, string[] former, Vector2 fallback, SettingsReadContext context)
        => ReadFloats(table, key, former, 2, context) is { } f ? new Vector2(f[0], f[1]) : fallback;

    public static Vector3 ReadVector3(SettingsTable? table, string key, string[] former, Vector3 fallback, SettingsReadContext context)
        => ReadFloats(table, key, former, 3, context) is { } f ? new Vector3(f[0], f[1], f[2]) : fallback;

    public static Color ReadColor(SettingsTable? table, string key, string[] former, Color fallback, SettingsReadContext context)
        => ReadFloats(table, key, former, 4, context) is { } f ? new Color(f[0], f[1], f[2], f[3]) : fallback;

    public static TimeSpan ReadTimeSpan(SettingsTable? table, string key, string[] former, TimeSpan fallback, double min, double max, SettingsReadContext context)
        => TimeSpan.FromSeconds(ReadNumber(table, key, former, fallback.TotalSeconds, min, max, context));

    private static float[]? ReadFloats(SettingsTable? table, string key, string[] former, int count, SettingsReadContext context)
    {
        if (!TryFind(table, key, former, out object? raw))
        {
            return null;
        }
        if (raw is List<object?> list && list.Count == count)
        {
            var result = new float[count];
            for (int i = 0; i < count; i++)
            {
                switch (list[i])
                {
                    case double d when !double.IsNaN(d) && !double.IsInfinity(d): result[i] = (float)d; break;
                    case long l: result[i] = l; break;
                    default:
                        context.Warn(key, $"{count} 個の数の配列ではありません。既定値を使います");
                        return null;
                }
            }
            return result;
        }
        context.Warn(key, $"{count} 個の数の配列ではありません({SettingsTable.FormatValue(raw)})。既定値を使います");
        return null;
    }

    /// <summary>配列(要素の読み方は生成コードが渡す。1 つでも読めなければ全体を既定値)。</summary>
    public static ImmutableArray<T> ReadArray<T>(
        SettingsTable? table, string key, string[] former, ImmutableArray<T> fallback,
        Func<object?, SettingsReadContext, (bool Ok, T Value)> element, SettingsReadContext context)
    {
        if (!TryFind(table, key, former, out object? raw))
        {
            return fallback;
        }
        if (raw is not List<object?> list)
        {
            context.Warn(key, "配列ではありません。既定値を使います");
            return fallback;
        }
        var builder = ImmutableArray.CreateBuilder<T>(list.Count);
        var elementContext = new SettingsReadContext(context.Section + "." + key);
        foreach (object? item in list)
        {
            (bool ok, T value) = element(item, elementContext);
            if (!ok)
            {
                context.Warn(key, "読めない要素があります。既定値を使います");
                return fallback;
            }
            builder.Add(value);
        }
        foreach (string warning in elementContext.Warnings)
        {
            context.Warn(key, warning);
        }
        return builder.MoveToImmutable();
    }

    /// <summary>入れ子の値の record(インラインの表)。</summary>
    public static T ReadRecord<T>(SettingsTable? table, string key, string[] former, T fallback,
        Func<SettingsTable, T, SettingsReadContext, T> read, SettingsReadContext context)
    {
        if (!TryFind(table, key, former, out object? raw))
        {
            return fallback;
        }
        if (raw is SettingsTable inner)
        {
            return read(inner, fallback, context);
        }
        context.Warn(key, "表ではありません。既定値を使います");
        return fallback;
    }

    // 配列の要素の読み方(生成コードが選ぶ)
    public static (bool, long) ElementInteger(object? raw, SettingsReadContext _) => raw is long l ? (true, l) : (false, 0);
    public static (bool, double) ElementNumber(object? raw, SettingsReadContext _) => raw switch { double d => (true, d), long l => (true, l), _ => (false, 0) };
    public static (bool, bool) ElementBool(object? raw, SettingsReadContext _) => raw is bool b ? (true, b) : (false, false);
    public static (bool, string) ElementString(object? raw, SettingsReadContext _) => raw is string s ? (true, s) : (false, "");

    public static (bool, TEnum) ElementEnum<TEnum>(object? raw, SettingsReadContext _) where TEnum : struct, Enum
        => raw is string s && !IsNumeric(s) && Enum.TryParse(s, false, out TEnum v) && Enum.IsDefined(v) ? (true, v) : (false, default);

    public static (bool, T) ElementRecord<T>(object? raw, SettingsReadContext context, T defaults, Func<SettingsTable, T, SettingsReadContext, T> read)
        => raw is SettingsTable t ? (true, read(t, defaults, context)) : (false, defaults);

    // ===== 書き込み =====

    /// <summary>既定値と同じなら取り除き、違えば書く(<paramref name="includeDefaults"/> なら常に書く)。旧名のキーは取り除く。</summary>
    public static void Put(SettingsTable table, string key, string[] former, object? raw, bool isDefault, bool includeDefaults)
    {
        foreach (string name in former)
        {
            table.Remove(name);
        }
        if (isDefault && !includeDefaults)
        {
            table.Remove(key);
        }
        else
        {
            table.Set(key, raw);
        }
    }

    public static object ToRaw(bool v) => v;
    public static object ToRaw(long v) => v;
    public static object ToRaw(double v) => v;
    public static object ToRaw(string v) => v;
    public static object ToRawEnum<TEnum>(TEnum v) where TEnum : struct, Enum => v.ToString();
    public static object ToRaw(Vector2 v) => new List<object?> { (double)v.X, (double)v.Y };
    public static object ToRaw(Vector3 v) => new List<object?> { (double)v.X, (double)v.Y, (double)v.Z };
    public static object ToRaw(Color v) => new List<object?> { (double)v.R, (double)v.G, (double)v.B, (double)v.A };
    public static object ToRaw(TimeSpan v) => v.TotalSeconds;

    public static object ToRawArray<T>(ImmutableArray<T> values, Func<T, object?> element)
        => values.IsDefault ? new List<object?>() : values.Select(element).ToList();

    public static object ToRawRecord<T>(T value, T defaults, Action<SettingsTable, T, T> write)
    {
        var table = new SettingsTable();
        write(table, value, defaults);
        return table;
    }

    public static bool SameArray<T>(ImmutableArray<T> a, ImmutableArray<T> b)
        => a.IsDefault ? b.IsDefault || b.Length == 0 : !b.IsDefault && a.SequenceEqual(b);

    // ===== 検証(厳格) =====

    public static string? CheckRange(string key, double value, double min, double max)
        => double.IsNaN(value) || value < min || value > max ? $"{key} は {Format(min)}〜{Format(max)} の範囲にしてください({Format(value)})" : null;

    public static string? CheckEnum<TEnum>(string key, TEnum value) where TEnum : struct, Enum
        => Enum.IsDefined(value) ? null : $"{key} は {typeof(TEnum).Name} の定義された値にしてください({value})";

    public static string? CheckNotNull(string key, object? value) => value == null ? $"{key} は null にできません" : null;

    public static string? CheckArray<T>(string key, ImmutableArray<T> values, Func<T, string?> element)
    {
        if (values.IsDefault)
        {
            return $"{key} は default(ImmutableArray)にできません(空なら ImmutableArray<T>.Empty)";
        }
        for (int i = 0; i < values.Length; i++)
        {
            if (element(values[i]) is { } error)
            {
                return $"{key}[{i}]: {error}";
            }
        }
        return null;
    }

    public static string Format(double v) => v.ToString("0.###", CultureInfo.InvariantCulture);
}
