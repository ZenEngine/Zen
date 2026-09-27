using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.Reflection;
using Tomlyn.Model;

using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Settings
{
    /// <summary>
    /// C# 設定オブジェクト([Config] メンバ)と TOML テーブルの相互変換。
    /// 書き出しは「既定値と異なるメンバだけ」(スパース)= 層上書きの最小差分。
    /// </summary>
    public static class TomlConfig
    {
        // ===== 書き出し(スパース) =====

        /// <summary>section パス配下に、既定と異なるメンバだけを書き込む。空になった節は作らない。</summary>
        public static void WriteSection(TomlTable root, string section, object instance, object defaults)
        {
            object? table = WriteObject(instance, defaults);
            if (table is TomlTable t && t.Count > 0)
            {
                GetOrCreateTable(root, section)[LeafKey(section)] = t;
            }
        }

        private static object? WriteObject(object instance, object defaults)
        {
            var table = new TomlTable();
            foreach (PropertyInfo p in ConfigReflector.ConfigProperties(instance.GetType()))
            {
                object? value = p.GetValue(instance);
                object? def = p.GetValue(defaults);
                if (WriteMember(p.PropertyType, value, def) is { } tomlValue)
                {
                    table[p.Name] = tomlValue;
                }
            }
            return table;
        }

        private static object? WriteMember(Type t, object? value, object? def)
        {
            // アダプタ持ちの型(AssetId 等)は Reflection と同じ変換でスカラ化する。分解して
            // メンバごとに書くと Guid 半分(ulong)が TOML の符号付き 64bit に収まらず落ちる。
            if (ConfigReflector.AdapterFor(t) is { } adapter)
            {
                return Equals(value, def) ? null : ScalarToToml(adapter.ToValue(t, value));
            }
            if (t.IsEnum)
            {
                return Equals(value, def) ? null : (value?.ToString());
            }
            if (IsScalar(t))
            {
                return Equals(value, def) ? null : ToToml(t, value);
            }
            if (IsList(t, out Type? elem) && value is IEnumerable list)
            {
                // 既定と等しければ省略。違えば全体を書く。
                if (SequenceEquals(value, def)) return null;
                bool objectElements = !IsScalar(elem!) && !elem!.IsEnum && ConfigReflector.AdapterFor(elem!) == null;
                if (objectElements)
                {
                    // 要素がオブジェクト(設定レコード)ならテーブル配列([[Section.Member]])。要素は既定インスタンスと
                    // 違うメンバだけ(読み側は既定インスタンスへ部分適用するので疎で足りる)。
                    var tables = new TomlTableArray();
                    foreach (object? item in list)
                    {
                        if (item == null) continue;
                        object elementDefaults = Activator.CreateInstance(elem!)!;
                        tables.Add(WriteObject(item, elementDefaults) as TomlTable ?? new TomlTable());
                    }
                    return tables;
                }
                var arr = new TomlArray();
                foreach (object? item in list)
                {
                    arr.Add(ToToml(elem!, item) ?? string.Empty);
                }
                return arr;
            }
            if (value != null)
            {
                // ネストした設定オブジェクト。変わった子だけの部分テーブル。
                object childDefaults = def ?? Activator.CreateInstance(t)!;
                if (WriteObject(value, childDefaults) is TomlTable sub && sub.Count > 0)
                {
                    return sub;
                }
            }
            return null;
        }

        private static object? ToToml(Type t, object? value)
        {
            if (value == null) return null;
            if (t == typeof(bool)) return (bool)value;
            if (t == typeof(string)) return (string)value;
            if (t == typeof(float) || t == typeof(double)) return Convert.ToDouble(value);
            if (t.IsEnum) return value.ToString();
            // TOML の整数は符号付き 64bit。ulong は上位ビットが立つ値を持ちうるので
            // ビットパターンのまま渡す(読み側で同じく unchecked で戻す)。
            if (t == typeof(ulong)) return unchecked((long)(ulong)value);
            return Convert.ToInt64(value);
        }

        /// <summary>アダプタが返したスカラを TOML 値へ(文字列/整数/実数/真偽のいずれか)。</summary>
        private static object? ScalarToToml(PropertyValue value) =>
            value is ScalarValue s ? s.Boxed switch
            {
                null => null,
                bool b => b,
                string str => str,
                float f => (double)f,
                double d => d,
                ulong u => unchecked((long)u),
                IConvertible c => Convert.ToInt64(c),
                object o => o.ToString(),
            }
            : null;

        // ===== 読み込み =====

        /// <summary>section パスの節を instance へ適用する(存在するキーのみ。層の上書き用)。</summary>
        public static void ApplySection(TomlTable root, string section, object instance)
        {
            if (FindTable(root, section) is { } table)
            {
                ApplyObject(table, instance);
            }
        }

        private static void ApplyObject(TomlTable table, object instance)
        {
            foreach (PropertyInfo p in ConfigReflector.ConfigProperties(instance.GetType()))
            {
                if (table.TryGetValue(p.Name, out object? tomlValue))
                {
                    object? converted = ReadMember(p.PropertyType, tomlValue, p.GetValue(instance));
                    if (converted != null || !p.PropertyType.IsValueType)
                    {
                        p.SetValue(instance, converted);
                    }
                }
            }
        }

        private static object? ReadMember(Type t, object? tomlValue, object? current)
        {
            if (tomlValue == null) return current;
            if (ConfigReflector.AdapterFor(t) is { } adapter)
            {
                return adapter.FromValue(t, new ScalarValue(tomlValue), current);
            }
            if (t == typeof(bool)) return Convert.ToBoolean(tomlValue);
            if (t == typeof(string)) return tomlValue.ToString();
            if (t == typeof(float)) return Convert.ToSingle(tomlValue, CultureInfo.InvariantCulture);
            if (t == typeof(double)) return Convert.ToDouble(tomlValue, CultureInfo.InvariantCulture);
            if (t == typeof(ulong)) return unchecked((ulong)Convert.ToInt64(tomlValue)); // 書き側の逆
            if (IsIntegral(t)) return Convert.ChangeType(Convert.ToInt64(tomlValue), t);
            if (t.IsEnum)
            {
                return tomlValue is string name && Enum.TryParse(t, name, out object? e)
                    ? e
                    : Enum.ToObject(t, Convert.ToInt64(tomlValue));
            }
            if (IsList(t, out Type? elem) && tomlValue is IEnumerable items && tomlValue is TomlArray or TomlTableArray)
            {
                // 値の配列(TomlArray)もテーブル配列(TomlTableArray = オブジェクト要素)も同じ経路。
                var listType = typeof(List<>).MakeGenericType(elem!);
                var list = (IList)Activator.CreateInstance(listType)!;
                foreach (object? item in items)
                {
                    list.Add(ReadMember(elem!, item, null));
                }
                return list;
            }
            if (tomlValue is TomlTable sub)
            {
                object target = current ?? Activator.CreateInstance(t)!;
                ApplyObject(sub, target);
                return target;
            }
            return current;
        }

        // ===== section パス("A.B.C")のテーブル操作 =====

        private static TomlTable GetOrCreateTable(TomlTable root, string section)
        {
            string[] parts = section.Split('.');
            TomlTable cur = root;
            for (int i = 0; i < parts.Length - 1; i++)
            {
                if (cur.TryGetValue(parts[i], out object? next) && next is TomlTable t)
                {
                    cur = t;
                }
                else
                {
                    var created = new TomlTable();
                    cur[parts[i]] = created;
                    cur = created;
                }
            }
            return cur;
        }

        private static string LeafKey(string section)
        {
            int i = section.LastIndexOf('.');
            return i < 0 ? section : section[(i + 1)..];
        }

        private static TomlTable? FindTable(TomlTable root, string section)
        {
            TomlTable cur = root;
            foreach (string part in section.Split('.'))
            {
                if (cur.TryGetValue(part, out object? next) && next is TomlTable t)
                {
                    cur = t;
                }
                else
                {
                    return null;
                }
            }
            return cur;
        }

        // ===== 型判定 =====

        private static bool IsScalar(Type t) =>
            t == typeof(bool) || t == typeof(string) || t == typeof(float) || t == typeof(double) || IsIntegral(t);

        private static bool IsIntegral(Type t) =>
            t == typeof(byte) || t == typeof(sbyte) || t == typeof(short) || t == typeof(ushort) ||
            t == typeof(int) || t == typeof(uint) || t == typeof(long) || t == typeof(ulong);

        private static bool IsList(Type t, out Type? element)
        {
            element = null;
            if (t == typeof(string)) return false;
            if (t.IsArray) { element = t.GetElementType(); return element != null; }
            if (t.IsGenericType)
            {
                Type def = t.GetGenericTypeDefinition();
                if (def == typeof(List<>) || def == typeof(IList<>) || def == typeof(IReadOnlyList<>))
                {
                    element = t.GetGenericArguments()[0];
                    return true;
                }
            }
            return false;
        }

        private static bool SequenceEquals(object? a, object? b)
        {
            if (a is not IEnumerable ea || b is not IEnumerable eb) return Equals(a, b);
            IEnumerator x = ea.GetEnumerator();
            IEnumerator y = eb.GetEnumerator();
            while (true)
            {
                bool hx = x.MoveNext();
                bool hy = y.MoveNext();
                if (hx != hy) return false;
                if (!hx) return true;
                if (!Equals(x.Current, y.Current)) return false;
            }
        }
    }
}
